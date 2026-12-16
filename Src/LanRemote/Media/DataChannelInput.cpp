#include <LanRemote/Media/Detail/EndpointState.hpp>
#include <LanRemote/Media/Detail/GstHelpers.hpp>
#include <LanRemote/Media/Detail/Sequence.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <stdexcept>
#include <utility>

namespace lr::media
{
    namespace
    {
        constexpr char ChannelLabel[] = "lanremote-input-v1";
        constexpr char MotionLabel[] = "lanremote-motion-v1";
        constexpr std::size_t InputSize = InputPacket{}.size();

        auto ChannelOpen(GstWebRTCDataChannel* Channel) noexcept
            -> bool
        {
            if (!Channel)
            {
                return false;
            }
            GstWebRTCDataChannelState Status = GST_WEBRTC_DATA_CHANNEL_STATE_CONNECTING;
            g_object_get(Channel, "ready-state", &Status, nullptr);
            return Status == GST_WEBRTC_DATA_CHANNEL_STATE_OPEN;
        }

        auto BufferedInput(GstWebRTCDataChannel* Channel) noexcept
            -> guint64
        {
            guint64 Buffered = 0;
            g_object_get(Channel, "buffered-amount", &Buffered, nullptr);
            return Buffered;
        }

        auto SendInputPacket(GstWebRTCDataChannel* Channel, std::span<const std::uint8_t> Packet) noexcept
            -> bool
        {
            auto* Message = g_bytes_new(Packet.data(), Packet.size());
            const bool Sent = gst_webrtc_data_channel_send_data_full(Channel, Message, nullptr) != FALSE;
            g_bytes_unref(Message);
            return Sent;
        }

        constexpr auto UsesPointer(InputKind Kind) noexcept
            -> bool
        {
            return Kind == InputKind::Button || Kind == InputKind::Wheel ||
                Kind == InputKind::RelativeMove;
        }

        // DataChannel 运动序号保持原有小端序协议契约，不得改动字节序。
        constexpr auto WriteSequence(std::span<std::uint8_t, 4> OutBytes, std::uint32_t Value) noexcept
            -> void
        {
            for (auto& Byte : OutBytes)
            {
                Byte = static_cast<std::uint8_t>(Value);
                Value >>= 8;
            }
        }

        constexpr auto ReadSequence(std::span<const std::uint8_t, 4> InBytes) noexcept
            -> std::uint32_t
        {
            return std::uint32_t{InBytes[0]} | (std::uint32_t{InBytes[1]} << 8) |
                (std::uint32_t{InBytes[2]} << 16) | (std::uint32_t{InBytes[3]} << 24);
        }
    } // namespace

    auto Endpoint::EndpointState::AttachDataChannelSignals()
        -> void
    {
        g_signal_connect(Rtc, "prepare-data-channel",
            G_CALLBACK(+[](GstElement*, GstWebRTCDataChannel* Target, gboolean Local, gpointer Data)
                { static_cast<EndpointState*>(Data)->PrepareChannel(Target, Local != FALSE); }),
            this);
        g_signal_connect(Rtc, "on-data-channel",
            G_CALLBACK(+[](GstElement*, GstWebRTCDataChannel* Target, gpointer Data)
                { static_cast<EndpointState*>(Data)->PrepareChannel(Target, false); }),
            this);
    }

#ifdef _WIN32
    auto Endpoint::EndpointState::SyncCursorCapture()
        -> void
    {
        const bool CaptureVisible = DesiredCursorCapture.load(std::memory_order_relaxed);
        if (CaptureVisible == CursorCaptured)
        {
            return;
        }
        if (NativeCapture)
        {
            if (NativeCapture->SetCursorCapture(CaptureVisible))
            {
                CursorCaptured = CaptureVisible;
            }
        }
        else if (DesktopSource)
        {
            g_object_set(DesktopSource, "show-cursor", CaptureVisible, nullptr);
            CursorCaptured = CaptureVisible;
        }
    }
#endif

    auto Endpoint::EndpointState::ApplyInput(Input Event)
        -> void
    {
        if (Event.Kind == InputKind::CaptureCursor)
        {
            DesiredCursorCapture.store(Event.A != 0, std::memory_order_relaxed);
            return;
        }
        try
        {
            Options.Input(Event);
        }
        catch (...)
        {
        }
    }

    auto Endpoint::EndpointState::ReceiveInput(GBytes* Message, bool Motion)
        -> void
    {
        if (!Message || Stopping || !Options.Input)
        {
            return;
        }
        gsize Size = 0;
        const auto* Raw = static_cast<const std::uint8_t*>(g_bytes_get_data(Message, &Size));
        const std::span<const std::uint8_t> Packet(Raw, Size);
        std::scoped_lock Lock(InputMutex);
        if (InputClosed || Stopping)
        {
            return;
        }
        if (Motion)
        {
            if (Size != InputSize + 8)
            {
                return;
            }
            const auto Event = DecodeInput(Packet.first<InputSize>());
            const auto Epoch = ReadSequence(Packet.subspan<InputSize, 4>());
            const auto Sequence = ReadSequence(Packet.last<4>());
            if (!Event || Event->Kind != InputKind::Move ||
                !detail::NewerSequence(Sequence, MotionSequence) ||
                detail::NewerSequence(InputEpoch, Epoch))
            {
                return;
            }
            MotionSequence = Sequence;
            if (Epoch == InputEpoch)
            {
                ApplyInput(*Event);
            }
            else
            {
                PendingMotion = QueuedMotion{Epoch, *Event};
            }
            return;
        }
        if (Size != InputSize && Size != 2 * InputSize)
        {
            return;
        }
        // 可靠通道每帧必使发送端 InputEpoch 递增一次；先推进代次再做内容校验，杜绝收发代次永久漂移。
        ++InputEpoch;
        const auto Event = DecodeInput(Packet.last<InputSize>());
        if (Event)
        {
            bool ValidPrefix = true;
            if (Size == 2 * InputSize)
            {
                const auto Position = DecodeInput(Packet.first<InputSize>());
                if (!Position || Position->Kind != InputKind::Move || !UsesPointer(Event->Kind))
                {
                    ValidPrefix = false;
                }
                else
                {
                    ApplyInput(*Position);
                }
            }
            if (ValidPrefix)
            {
                ApplyInput(*Event);
            }
        }
        // A drag move can arrive before its button-down. Keep only the newest position
        // until that edge arrives, and never apply a pre-release move after button-up.
        if (PendingMotion && !detail::NewerSequence(PendingMotion->Epoch, InputEpoch))
        {
            if (PendingMotion->Epoch == InputEpoch)
            {
                ApplyInput(PendingMotion->Event);
            }
            PendingMotion.reset();
        }
    }

    auto Endpoint::EndpointState::PrepareChannel(GstWebRTCDataChannel* Candidate, bool Local)
        -> void
    {
        if (Local != Options.Sending)
        {
            return;
        }
        gchar* Label = nullptr;
        gboolean Ordered = FALSE;
        gint Retries = 0;
        gint Lifetime = 0;
        g_object_get(Candidate, "label", &Label, "ordered", &Ordered, "max-retransmits", &Retries,
            "max-packet-lifetime", &Lifetime, nullptr);
        const auto Name = detail::OwnedString(Label);
        const bool Motion = Name == MotionLabel && !Ordered && Retries == 0 && Lifetime == -1;
        if (!Motion && (Name != ChannelLabel || !Ordered || Retries != -1 || Lifetime != -1))
        {
            return;
        }
        std::scoped_lock Lock(Mutex);
        auto& Target = Motion ? MotionChannel : Channel;
        if (Target || Stopping)
        {
            return;
        }
        Target = static_cast<GstWebRTCDataChannel*>(g_object_ref(Candidate));
        auto& OpenFlag = Motion ? MotionIsOpen : ChannelIsOpen;
        OpenFlag.store(ChannelOpen(Candidate), std::memory_order_release);
        g_signal_connect(Candidate, "notify::ready-state",
            G_CALLBACK(+[](GObject* Obj, GParamSpec*, gpointer Data)
                {
                    auto* Flag = static_cast<std::atomic<bool>*>(Data);
                    Flag->store(ChannelOpen(GST_WEBRTC_DATA_CHANNEL(Obj)), std::memory_order_release);
                }),
            &OpenFlag);
        if (!Options.Sending)
        {
#ifndef _WIN32
            if (!Motion)
            {
                g_signal_connect(Candidate, "on-close",
                    G_CALLBACK(+[](GstWebRTCDataChannel*, gpointer Data)
                        { static_cast<EndpointState*>(Data)->InputChannelClosed.release(); }),
                    this);
            }
#endif
            return;
        }
        if (Motion)
        {
            g_signal_connect(Candidate, "on-message-data",
                G_CALLBACK(+[](GstWebRTCDataChannel*, GBytes* Packet, gpointer Data)
                    { static_cast<EndpointState*>(Data)->ReceiveInput(Packet, true); }),
                this);
            return;
        }
        g_signal_connect(Candidate, "on-message-data",
            G_CALLBACK(+[](GstWebRTCDataChannel*, GBytes* Packet, gpointer Data)
                { static_cast<EndpointState*>(Data)->ReceiveInput(Packet, false); }),
            this);
        g_signal_connect(Candidate, "on-close",
            G_CALLBACK(+[](GstWebRTCDataChannel*, gpointer Data)
                {
                    auto& Self = *static_cast<EndpointState*>(Data);
                    std::scoped_lock InputLock(Self.InputMutex);
                    Self.InputClosed = true;
                    if (Self.Options.Release)
                    {
                        Self.Options.Release();
                    }
                }),
            this);
    }

    auto Endpoint::EndpointState::CreateDataChannels()
        -> void
    {
        GstWebRTCDataChannel* Raw = nullptr;
        auto* Structure = gst_structure_new("options", "ordered", G_TYPE_BOOLEAN, TRUE, nullptr);
        g_signal_emit_by_name(Rtc, "create-data-channel", ChannelLabel, Structure, &Raw);
        gst_structure_free(Structure);
        const auto Reliable = detail::Gobject(Raw);
        if (!Reliable || !Channel)
        {
            throw std::runtime_error("cannot create reliable ordered DataChannel");
        }
        Raw = nullptr;
        Structure = gst_structure_new("options", "ordered", G_TYPE_BOOLEAN, FALSE, "max-retransmits",
            G_TYPE_INT, 0, nullptr);
        g_signal_emit_by_name(Rtc, "create-data-channel", MotionLabel, Structure, &Raw);
        gst_structure_free(Structure);
        const auto Motion = detail::Gobject(Raw);
        (void)Motion;
    }

    auto Endpoint::EndpointState::CloseDataChannels(GstWebRTCDataChannel*& ClosingChannel,
        GstWebRTCDataChannel*& ClosingMotion)
        -> void
    {
        {
            std::scoped_lock Guard(Mutex);
            ChannelIsOpen.store(false, std::memory_order_release);
            MotionIsOpen.store(false, std::memory_order_release);
            ClosingChannel = std::exchange(Channel, nullptr);
            ClosingMotion = std::exchange(MotionChannel, nullptr);
        }
        if (ClosingMotion)
        {
            gst_webrtc_data_channel_close(ClosingMotion);
        }
        if (ClosingChannel)
        {
            gst_webrtc_data_channel_close(ClosingChannel);
#ifndef _WIN32
            if (!Options.Sending)
            {
                GstWebRTCDataChannelState Status{};
                g_object_get(ClosingChannel, "ready-state", &Status, nullptr);
                // Keep SCTP alive for queued input and the stream reset, bounded if the peer is gone.
                if (Status == GST_WEBRTC_DATA_CHANNEL_STATE_CLOSING)
                {
                    InputChannelClosed.try_acquire_for(std::chrono::milliseconds(250));
                }
            }
#endif
        }
    }

    auto Endpoint::EndpointState::CleanupDataChannels(GstWebRTCDataChannel* ClosingChannel,
        GstWebRTCDataChannel* ClosingMotion)
        -> void
    {
        for (auto* Closing : {ClosingChannel, ClosingMotion})
        {
            if (!Closing)
            {
                continue;
            }
            g_signal_handlers_disconnect_by_data(Closing, this);
            g_signal_handlers_disconnect_by_data(Closing, &ChannelIsOpen);
            g_signal_handlers_disconnect_by_data(Closing, &MotionIsOpen);
            g_object_unref(Closing);
        }
    }

    bool Endpoint::DataReady() const
    {
        return State->ChannelIsOpen.load(std::memory_order_acquire);
    }

    InputSendResult Endpoint::Send(Input Event)
    {
        auto& S = *State;
        if (S.Options.Sending || S.Stopping.load(std::memory_order_acquire))
        {
            return InputSendResult::Unavailable;
        }
        if (!S.ChannelIsOpen.load(std::memory_order_acquire))
        {
            return InputSendResult::Unavailable;
        }
        // 在锁内增加 GObject 引用计数，彻底消除与 ~EndpointState() 并发释放造成的悬空指针竞态。
        detail::GObjectPtr<GstWebRTCDataChannel> Reliable;
        detail::GObjectPtr<GstWebRTCDataChannel> MotionChannel;
        {
            std::scoped_lock Lock(S.Mutex);
            if (!S.Channel || !S.ChannelIsOpen.load(std::memory_order_acquire))
            {
                return InputSendResult::Unavailable;
            }
            Reliable.reset(static_cast<GstWebRTCDataChannel*>(g_object_ref(S.Channel)));
            if (Event.Kind == InputKind::Move && S.MotionChannel &&
                S.MotionIsOpen.load(std::memory_order_acquire))
            {
                MotionChannel.reset(static_cast<GstWebRTCDataChannel*>(g_object_ref(S.MotionChannel)));
            }
        }
        std::scoped_lock InputLock(S.InputMutex);
        const auto Value = EncodeInput(Event);
        if (MotionChannel)
        {
            S.UnconfirmedPointer = Event;
            std::array<std::uint8_t, InputSize + 8> Packet{};
            // Superseded absolute positions may be dropped. A click or wheel still carries its position.
            if (BufferedInput(MotionChannel.get()) >= 2 * Packet.size())
            {
                return InputSendResult::Sent;
            }
            std::ranges::copy(Value, Packet.begin());
            const auto PacketBytes = std::span(Packet);
            WriteSequence(PacketBytes.subspan<InputSize, 4>(), S.InputEpoch);
            WriteSequence(PacketBytes.last<4>(), ++S.MotionSequence);
            if (SendInputPacket(MotionChannel.get(), Packet))
            {
                return InputSendResult::Sent;
            }
        }
        const bool Motion = Event.Kind == InputKind::Move || Event.Kind == InputKind::RelativeMove ||
            Event.Kind == InputKind::RawRelativeMove;
        const guint64 Limit = S.Options.Video.JitterMs <= 25 ? (Motion ? 256u : 4096u) : 32768u;
        if (BufferedInput(Reliable.get()) > Limit)
        {
            // 高频绝对移动在 SCTP 回退拥塞时可合并覆盖，绝不返回 Backpressured 堵死后续点击/按键。
            if (Event.Kind == InputKind::Move)
            {
                S.UnconfirmedPointer = Event;
                return InputSendResult::Sent;
            }
            return InputSendResult::Backpressured;
        }
        if (S.UnconfirmedPointer && UsesPointer(Event.Kind))
        {
            std::array<std::uint8_t, 2 * InputSize> Packet{};
            std::ranges::copy(EncodeInput(*S.UnconfirmedPointer), Packet.begin());
            std::ranges::copy(Value, Packet.begin() + InputSize);
            if (!SendInputPacket(Reliable.get(), Packet))
            {
                return InputSendResult::Unavailable;
            }
            S.UnconfirmedPointer.reset();
        }
        else if (!SendInputPacket(Reliable.get(), Value))
        {
            return InputSendResult::Unavailable;
        }
        if (Event.Kind == InputKind::Release || Event.Kind == InputKind::DisplayTarget ||
            Event.Kind == InputKind::Move)
        {
            S.UnconfirmedPointer.reset();
        }
        ++S.InputEpoch;
        return InputSendResult::Sent;
    }
} // namespace lr::media
