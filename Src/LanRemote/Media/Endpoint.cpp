#include <LanRemote/Media/Endpoint.hpp>

#ifdef _WIN32
#include "HdrCapture.hpp"
#include <LanRemote/Media/DirectLan.hpp>
#include <winsock2.h>
#include <windows.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video-converter.h>
#include <gst/video/videooverlay.h>
#else
#include <gst/video/gstvideodecoder.h>
#include <semaphore>
#endif
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>
#include <gst/base/gstbasesink.h>
#include <gst/rtp/gstrtphdrext.h>
#include <gst/video/video-event.h>
#include <gst/sdp/sdp.h>
#include <gst/webrtc/webrtc.h>

#include <atomic>
#include <algorithm>
#include <charconv>
#include <cstring>
#include <mutex>
#include <sstream>
#include <thread>
#include <utility>

namespace lr::media
{
    namespace
    {

        constexpr char ChannelLabel[] = "lanremote-input-v1";
        constexpr char MotionLabel[] = "lanremote-motion-v1";
        constexpr std::size_t InputSize = InputPacket{}.size();
        constexpr char TwccUri[] =
            "http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01";
        constexpr char PlayoutDelayUri[] =
            "http://www.webrtc.org/experiments/rtp-hdrext/playout-delay";
        constexpr char H264RtpOutput[] =
            " ! h264parse name=encoded ! "
            "video/x-h264,alignment=au,profile=constrained-baseline "
            "! rtph264pay name=pay config-interval=-1 pt=96 aggregate-mode=zero-latency "
            "! capsfilter "
            "caps=\"application/x-rtp,media=video,encoding-name=H264,payload=96,clock-rate=90000\"";

        // 标准 WebRTC playout-delay RTP 头扩展（min=0, max=0），触发 Chromium/Android MediaCodec 低延迟模式并压低抖动缓冲。
        struct LrPlayoutDelayExt
        {
            GstRTPHeaderExtension Parent;
        };

        struct LrPlayoutDelayExtClass
        {
            GstRTPHeaderExtensionClass ParentClass;
        };

        G_DEFINE_TYPE(LrPlayoutDelayExt, lr_playout_delay_ext, GST_TYPE_RTP_HEADER_EXTENSION)

        GstRTPHeaderExtensionFlags LrPlayoutDelaySupportedFlags(GstRTPHeaderExtension*)
        {
            return static_cast<GstRTPHeaderExtensionFlags>(
                GST_RTP_HEADER_EXTENSION_ONE_BYTE | GST_RTP_HEADER_EXTENSION_TWO_BYTE);
        }

        gsize LrPlayoutDelayMaxSize(GstRTPHeaderExtension*, const GstBuffer*)
        {
            return 3;
        }

        gssize LrPlayoutDelayWrite(GstRTPHeaderExtension*, const GstBuffer*, GstRTPHeaderExtensionFlags,
            GstBuffer*, guint8* Data, gsize Size)
        {
            if (!Data || Size < 3)
                return -1;
            Data[0] = 0;
            Data[1] = 0;
            Data[2] = 0;
            return 3;
        }

        gboolean LrPlayoutDelayRead(GstRTPHeaderExtension*, GstRTPHeaderExtensionFlags, const guint8*, gsize,
            GstBuffer*)
        {
            return TRUE;
        }

        gboolean LrPlayoutDelaySetCapsFromAttributes(GstRTPHeaderExtension* Ext, GstCaps* Caps)
        {
            return gst_rtp_header_extension_set_caps_from_attributes_helper(Ext, Caps, "");
        }

        void lr_playout_delay_ext_class_init(LrPlayoutDelayExtClass* Klass)
        {
            auto* ExtClass = GST_RTP_HEADER_EXTENSION_CLASS(Klass);
            ExtClass->get_supported_flags = LrPlayoutDelaySupportedFlags;
            ExtClass->get_max_size = LrPlayoutDelayMaxSize;
            ExtClass->write = LrPlayoutDelayWrite;
            ExtClass->read = LrPlayoutDelayRead;
            ExtClass->set_caps_from_attributes = LrPlayoutDelaySetCapsFromAttributes;
            gst_rtp_header_extension_class_set_uri(ExtClass, PlayoutDelayUri);
        }

        void lr_playout_delay_ext_init(LrPlayoutDelayExt*)
        {
        }

        GstRTPHeaderExtension* CreatePlayoutDelayExtension()
        {
            return GST_RTP_HEADER_EXTENSION(g_object_new(lr_playout_delay_ext_get_type(), nullptr));
        }

        std::once_flag Initialized;
    } // namespace

    bool ValidHostCandidate(std::string_view Text, IPv4 Peer);

    namespace
    {

        template <class T>
        auto Object(T* Value)
        {
            return std::unique_ptr<T, void (*)(T*)>(Value, [](T* P) { gst_object_unref(P); });
        }

        template <class T>
        auto Gobject(T* Value)
        {
            return std::unique_ptr<T, void (*)(T*)>(Value, [](T* P) { g_object_unref(P); });
        }

        auto SdpOwner(GstSDPMessage* Value)
        {
            return std::unique_ptr<GstSDPMessage, decltype(&gst_sdp_message_free)>(Value,
                gst_sdp_message_free);
        }

        auto DescOwner(GstWebRTCSessionDescription* Value)
        {
            return std::unique_ptr<GstWebRTCSessionDescription,
                decltype(&gst_webrtc_session_description_free)>(Value, gst_webrtc_session_description_free);
        }

        std::string OwnedString(gchar* Value)
        {
            std::unique_ptr<gchar, decltype(&g_free)> Owned(Value, g_free);
            return Value ? Value : "";
        }

        bool ChannelOpen(GstWebRTCDataChannel* Channel)
        {
            if (!Channel)
                return false;
            GstWebRTCDataChannelState Status = GST_WEBRTC_DATA_CHANNEL_STATE_CONNECTING;
            g_object_get(Channel, "ready-state", &Status, nullptr);
            return Status == GST_WEBRTC_DATA_CHANNEL_STATE_OPEN;
        }

        guint64 BufferedInput(GstWebRTCDataChannel* Channel)
        {
            guint64 Buffered = 0;
            g_object_get(Channel, "buffered-amount", &Buffered, nullptr);
            return Buffered;
        }

        bool SendInputPacket(GstWebRTCDataChannel* Channel, std::span<const std::uint8_t> Packet)
        {
            auto* Message = g_bytes_new(Packet.data(), Packet.size());
            const bool Sent = gst_webrtc_data_channel_send_data_full(Channel, Message, nullptr);
            g_bytes_unref(Message);
            return Sent;
        }

        bool UsesPointer(InputKind Kind)
        {
            return Kind == InputKind::Button || Kind == InputKind::Wheel || Kind == InputKind::RelativeMove;
        }

#ifdef _WIN32
        struct ThreadMmcssGuard
        {
            HANDLE Handle = nullptr;
            ~ThreadMmcssGuard()
            {
                if (!Handle)
                    return;
                using RevertFn = BOOL(WINAPI*)(HANDLE);
                static const auto Revert = []() -> RevertFn
                {
                    if (const auto Module = LoadLibraryW(L"avrt.dll"))
                        return reinterpret_cast<RevertFn>(
                            GetProcAddress(Module, "AvRevertMmThreadCharacteristics"));
                    return nullptr;
                }();
                if (Revert)
                    Revert(Handle);
            }
        };

        void ElevateMediaThreadPriority()
        {
            thread_local bool Elevated = false;
            thread_local ThreadMmcssGuard Guard{};
            if (Elevated)
                return;
            Elevated = true;
            using SetMmThreadFn = HANDLE(WINAPI*)(LPCWSTR, LPDWORD);
            static const auto SetMmThread = []() -> SetMmThreadFn
            {
                if (const auto Module = LoadLibraryW(L"avrt.dll"))
                    return reinterpret_cast<SetMmThreadFn>(
                        GetProcAddress(Module, "AvSetMmThreadCharacteristicsW"));
                return nullptr;
            }();
            if (SetMmThread)
            {
                DWORD TaskIndex = 0;
                Guard.Handle = SetMmThread(L"Games", &TaskIndex);
            }
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        }
#endif

        bool NewerSequence(std::uint32_t Value, std::uint32_t Previous)
        {
            const auto Distance = Value - Previous;
            return Distance && Distance < 0x80000000u;
        }

        void WriteSequence(std::span<std::uint8_t, 4> Bytes, std::uint32_t Value)
        {
            for (auto& Byte : Bytes)
            {
                Byte = static_cast<std::uint8_t>(Value);
                Value >>= 8;
            }
        }

        std::uint32_t ReadSequence(std::span<const std::uint8_t, 4> Bytes)
        {
            return std::uint32_t{Bytes[0]} | (std::uint32_t{Bytes[1]} << 8) |
                (std::uint32_t{Bytes[2]} << 16) | (std::uint32_t{Bytes[3]} << 24);
        }

        template <class T>
        bool ParseNumber(std::string_view Text, T& Result)
        {
            const auto Parsed = std::from_chars(Text.data(), Text.data() + Text.size(), Result);
            return Parsed.ec == std::errc() && Parsed.ptr == Text.data() + Text.size();
        }

        bool AllowedIceAddress(IPv4 Ip, IPv4 Peer, const IceConfig& Ice)
        {
            if (Ice.Route == MediaRoute::Lan)
                return Ip == Peer;
            if (Ice.Route == MediaRoute::TurnUdp || Ice.Route == MediaRoute::TurnTls)
                return Ip == Ice.Relay;
            return Ip.IsPublicUnicast() || (Ice.LoopbackTest && Ip.Value == 0x7f000001);
        }

        void CheckConnection(const GstSDPConnection* Connection, IPv4 Peer, const IceConfig& Ice)
        {
            if (!Connection || !Connection->nettype)
                return;
            if (!Connection->addrtype || !Connection->address ||
                std::string_view(Connection->nettype) != "IN" ||
                std::string_view(Connection->addrtype) != "IP4" ||
                (std::string_view(Connection->address) != "0.0.0.0" &&
                    !AllowedIceAddress(IPv4::Parse(Connection->address).value_or(IPv4{}), Peer, Ice)))
            {
                throw ProtocolError("SDP address outside the authenticated IPv4 link");
            }
        }

        unsigned KeepPeerCandidates(GstSDPMessage* Message, IPv4 Peer, const IceConfig& Ice)
        {
            unsigned Kept = 0;
            for (guint MediaIndex = 0; MediaIndex < gst_sdp_message_medias_len(Message); ++MediaIndex)
            {
                auto* Media = const_cast<GstSDPMedia*>(gst_sdp_message_get_media(Message, MediaIndex));
                for (gint Index = static_cast<gint>(gst_sdp_media_attributes_len(Media)) - 1; Index >= 0;
                    --Index)
                {
                    const auto* Attribute = gst_sdp_media_get_attribute(Media, static_cast<guint>(Index));
                    if (Attribute && std::string_view(Attribute->key) == "candidate")
                    {
                        if (Attribute->value && ValidIceCandidate(Attribute->value, Peer, Ice))
                            ++Kept;
                        else
                            gst_sdp_media_remove_attribute(Media, static_cast<guint>(Index));
                    }
                }
            }
            return Kept;
        }

        auto ValidatedSdp(std::string_view Text, IPv4 Peer, bool Sending, VideoCodec Codec, bool Audio,
            const IceConfig& Ice, LanPorts Ports = LanPorts::Application, bool DirectVideo = false)
        {
            if (Text.empty() || Text.size() > MaxMessage ||
                std::ranges::any_of(Text,
                    [](unsigned char C) { return C != '\r' && C != '\n' && (C < 32 || C > 126); }))
                throw ProtocolError("invalid SDP encoding");
            GstSDPMessage* Raw = nullptr;
            gst_sdp_message_new(&Raw);
            auto Message = SdpOwner(Raw);
            const unsigned Tracks = (DirectVideo ? 1u : 2u) + (Audio ? 1u : 0u);
            if (!Raw ||
                gst_sdp_message_parse_buffer(reinterpret_cast<const guint8*>(Text.data()),
                    static_cast<guint>(Text.size()), Raw) != GST_SDP_OK ||
                gst_sdp_message_medias_len(Raw) != Tracks)
            {
                throw ProtocolError("unexpected WebRTC track count");
            }
            CheckConnection(gst_sdp_message_get_connection(Raw), Peer, Ice);
            unsigned Candidates = 0;
            std::string LastRejectedCandidate;
            if (gst_sdp_message_get_attribute_val(Raw, "candidate"))
                throw ProtocolError("session-level ICE candidate rejected");
            const auto* Group = gst_sdp_message_get_attribute_val(Raw, "group");
            if (Tracks > 1 && (!Group || !std::string_view(Group).starts_with("BUNDLE ")))
                throw ProtocolError("BUNDLE is required");
            for (unsigned I = 0; I < Tracks; ++I)
            {
                const auto* Media = gst_sdp_message_get_media(Raw, I);
                if (!Media || !gst_sdp_media_get_media(Media) || !gst_sdp_media_get_proto(Media))
                    throw ProtocolError("invalid SDP track");
                const std::string_view MediaType = gst_sdp_media_get_media(Media);
                const std::string_view Protocol = gst_sdp_media_get_proto(Media);
                const bool IsVideoTrack = !DirectVideo && I == 0;
                const bool IsAudioTrack = Audio && (DirectVideo ? I == 0 : I == 1);
                if (IsVideoTrack || IsAudioTrack)
                {
                    const bool AudioTrack = IsAudioTrack;
                    const auto ExpectedPayload = AudioTrack ? std::string_view("111") : std::string_view("96");
                    const auto ExpectedCodec = AudioTrack ? std::string_view("111 opus/48000/2")
                        : Codec == VideoCodec::Av1        ? std::string_view("96 av1/90000")
                        : Codec == VideoCodec::Hevc       ? std::string_view("96 h265/90000")
                                                          : std::string_view("96 h264/90000");
                    const auto EqualsIgnoreAsciiCase = [](std::string_view Left, std::string_view Right)
                    {
                        if (Left.size() != Right.size())
                            return false;
                        for (std::size_t Pos = 0; Pos < Left.size(); ++Pos)
                        {
                            const auto A = static_cast<unsigned char>(Left[Pos]);
                            const auto B = static_cast<unsigned char>(Right[Pos]);
                            const auto LowA = (A >= 'A' && A <= 'Z') ? static_cast<unsigned char>(A + 32) : A;
                            const auto LowB = (B >= 'A' && B <= 'Z') ? static_cast<unsigned char>(B + 32) : B;
                            if (LowA != LowB)
                                return false;
                        }
                        return true;
                    };
                    bool FoundFormat = false;
                    for (unsigned F = 0; F < gst_sdp_media_formats_len(Media); ++F)
                    {
                        if (std::string_view(gst_sdp_media_get_format(Media, F)) == ExpectedPayload)
                        {
                            FoundFormat = true;
                            break;
                        }
                    }
                    bool FoundRtpMap = false;
                    for (unsigned A = 0; A < gst_sdp_media_attributes_len(Media); ++A)
                    {
                        const auto* Attr = gst_sdp_media_get_attribute(Media, A);
                        if (Attr && Attr->key && Attr->value && std::string_view(Attr->key) == "rtpmap" &&
                            EqualsIgnoreAsciiCase(Attr->value, ExpectedCodec))
                        {
                            FoundRtpMap = true;
                            break;
                        }
                    }
                    const bool ExactSingleFormat =
                        Ports != LanPorts::SystemAssigned ? gst_sdp_media_formats_len(Media) == 1 : FoundFormat;
                    if (MediaType != (AudioTrack ? "audio" : "video") || Protocol != "UDP/TLS/RTP/SAVPF" ||
                        !FoundRtpMap || !ExactSingleFormat ||
                        std::string_view(gst_sdp_media_get_format(Media, 0)) != ExpectedPayload ||
                        !gst_sdp_media_get_attribute_val(Media, Sending ? "sendonly" : "recvonly") ||
                        !gst_sdp_media_get_attribute_val(Media, "rtcp-mux"))
                        throw ProtocolError("unexpected RTP codec or direction");
                }
                else if (MediaType != "application" || Protocol != "UDP/DTLS/SCTP" ||
                    gst_sdp_media_formats_len(Media) != 1 ||
                    std::string_view(gst_sdp_media_get_format(Media, 0)) != "webrtc-datachannel")
                {
                    throw ProtocolError("invalid SDP DataChannel");
                }
                for (unsigned J = 0; J < gst_sdp_media_connections_len(Media); ++J)
                {
                    CheckConnection(gst_sdp_media_get_connection(Media, J), Peer, Ice);
                }
                std::string FirstRejected;
                auto* MutableMedia = const_cast<GstSDPMedia*>(Media);
                for (gint J = static_cast<gint>(gst_sdp_media_attributes_len(Media)) - 1; J >= 0; --J)
                {
                    const auto* Attribute = gst_sdp_media_get_attribute(Media, static_cast<guint>(J));
                    const std::string_view Key = Attribute->key;
                    if (Key == "candidate")
                    {
                        const bool Valid = Attribute->value &&
                            ValidIceCandidate(Attribute->value, Peer, Ice, Ports) && Candidates < 8;
                        if (Valid)
                        {
                            ++Candidates;
                        }
                        else if (Ports == LanPorts::SystemAssigned)
                        {
                            // Normalize IPv4-mapped IPv6 (::ffff:a.b.c.d) sent by dual-stack mobile sockets.
                            std::string Normalized;
                            if (Attribute->value)
                            {
                                const std::string_view RawVal(Attribute->value);
                                const std::string Mapped = "::ffff:" + Peer.Str();
                                const auto Pos = RawVal.find(Mapped);
                                if (Pos != std::string_view::npos)
                                {
                                    Normalized = std::string(RawVal.substr(0, Pos)) + Peer.Str() +
                                        std::string(RawVal.substr(Pos + Mapped.size()));
                                }
                            }
                            if (!Normalized.empty() && ValidIceCandidate(Normalized, Peer, Ice, Ports) &&
                                Candidates < 8)
                            {
                                gst_sdp_media_remove_attribute(MutableMedia, static_cast<guint>(J));
                                gst_sdp_media_add_attribute(MutableMedia, "candidate", Normalized.c_str());
                                ++Candidates;
                            }
                            else
                            {
                                if (FirstRejected.empty() && Attribute->value)
                                    FirstRejected = Attribute->value;
                                gst_sdp_media_remove_attribute(MutableMedia, static_cast<guint>(J));
                            }
                        }
                        else
                        {
                            const std::string Detail = Attribute->value ? std::string(Attribute->value) : std::string("<null>");
                            throw ProtocolError("ICE candidate outside the authenticated IPv4 link (peer=" +
                                Peer.Str() + " cand=" + Detail + ")");
                        }
                    }
                    else if (Key == "remote-candidates" || Key == "rtcp" || Key == "ice-lite")
                    {
                        if (Ports == LanPorts::SystemAssigned)
                            gst_sdp_media_remove_attribute(MutableMedia, static_cast<guint>(J));
                        else
                            throw ProtocolError("unsupported SDP transport attribute");
                    }
                }
                if (!Candidates && !FirstRejected.empty())
                {
                    // Remember the first rejected candidate for diagnostics if no valid candidate exists across all tracks.
                    LastRejectedCandidate = std::move(FirstRejected);
                }
            }
            if (!Candidates)
            {
                if (!LastRejectedCandidate.empty())
                {
                    std::istringstream Bad{LastRejectedCandidate};
                    std::string F0, F1, F2, F3, F4, F5, F6, F7, F8;
                    Bad >> F0 >> F1 >> F2 >> F3 >> F4 >> F5 >> F6 >> F7 >> F8;
                    throw ProtocolError("ICE_reject p=" + Peer.Str() + " a=" + F4 + " pt=" + F5 +
                        " k=" + F7 + " x=" + F8 + " pr=" + F2);
                }
                throw ProtocolError("SDP has no approved ICE candidate");
            }
            return Message;
        }

        struct PromiseReply
        {
            bool Done = false;
            std::mutex Mutex;
            std::string Error;
            GstWebRTCSessionDescription* Description = nullptr;
            const char* ResultKey = nullptr;

            ~PromiseReply()
            {
                if (Description)
                    gst_webrtc_session_description_free(Description);
            }
        };

        struct NetworkMeasurements
        {
            std::atomic<double> Rtt{-1}, Jitter{-1};
            std::atomic<std::int64_t> Lost{-1};
            std::atomic<std::uint64_t> Received{0};
        };

        void QueryNetworkStats(GstElement* Rtc, const std::shared_ptr<NetworkMeasurements>& Values)
        {
            auto* Data = new std::shared_ptr<NetworkMeasurements>(Values);
            auto* Promise = gst_promise_new_with_change_func(
                [](GstPromise* Completed, gpointer UserData)
                {
                    if (gst_promise_wait(Completed) != GST_PROMISE_RESULT_REPLIED)
                        return;
                    const auto* Report = gst_promise_get_reply(Completed);
                    if (!Report)
                        return;
                    auto& Result = **static_cast<std::shared_ptr<NetworkMeasurements>*>(UserData);
                    std::string_view Selected;
                    for (int I = 0; I < gst_structure_n_fields(Report); ++I)
                    {
                        const auto* Value =
                            gst_structure_get_value(Report, gst_structure_nth_field_name(Report, I));
                        if (!GST_VALUE_HOLDS_STRUCTURE(Value))
                            continue;
                        const auto* Stats = gst_value_get_structure(Value);
                        if (const auto* Id = gst_structure_get_string(Stats, "selected-candidate-pair-id"))
                            Selected = Id;
                        if (gst_structure_has_name(Stats, "candidate-pair") && Result.Rtt.load() < 0.0)
                        {
                            double Seconds = 0;
                            if (gst_structure_get_double(Stats, "current-round-trip-time", &Seconds) && Seconds > 0.0)
                                Result.Rtt = Seconds * 1000.;
                        }
                        const auto* Kind = gst_structure_get_string(Stats, "kind");
                        if (!gst_structure_has_name(Stats, "inbound-rtp") || !Kind ||
                            std::string_view(Kind) != "video")
                            continue;
                        double Jitter = 0;
                        gint64 Lost = 0;
                        guint64 Received = 0;
                        if (gst_structure_get_double(Stats, "jitter", &Jitter))
                            Result.Jitter = Jitter * 1000.;
                        if (gst_structure_get_int64(Stats, "packets-lost", &Lost))
                            Result.Lost = std::max<gint64>(0, Lost);
                        if (gst_structure_get_uint64(Stats, "packets-received", &Received))
                            Result.Received = Received;
                    }
                    if (Selected.empty())
                        return;
                    const auto* Value = gst_structure_get_value(Report, Selected.data());
                    if (Value && GST_VALUE_HOLDS_STRUCTURE(Value))
                    {
                        double Seconds = 0;
                        if (gst_structure_get_double(gst_value_get_structure(Value),
                                "current-round-trip-time", &Seconds))
                            Result.Rtt = Seconds * 1000.;
                    }
                },
                Data,
                [](gpointer Owned) { delete static_cast<std::shared_ptr<NetworkMeasurements>*>(Owned); });
            g_signal_emit_by_name(Rtc, "get-stats", nullptr, Promise);
            gst_promise_unref(Promise);
        }

        template <class... Args>
        std::shared_ptr<PromiseReply> Action(GstElement* Element, const char* Name, const char* ResultKey,
            Args... Arguments)
        {
            auto Result = std::make_shared<PromiseReply>();
            Result->ResultKey = ResultKey;
            auto* Data = new std::shared_ptr<PromiseReply>(Result);
            auto* Promise = gst_promise_new_with_change_func(
                [](GstPromise* Completed, gpointer Data)
                {
                    auto& Reply = **static_cast<std::shared_ptr<PromiseReply>*>(Data);
                    std::scoped_lock Lock(Reply.Mutex);
                    const auto Status = gst_promise_wait(Completed);
                    const auto* Structure =
                        Status == GST_PROMISE_RESULT_REPLIED ? gst_promise_get_reply(Completed) : nullptr;
                    if (Status != GST_PROMISE_RESULT_REPLIED)
                        Reply.Error = "WebRTC action was interrupted";
                    else if (Structure && gst_structure_has_field(Structure, "error"))
                    {
                        GError* Error = nullptr;
                        gst_structure_get(Structure, "error", G_TYPE_ERROR, &Error, nullptr);
                        Reply.Error = Error ? Error->message : "WebRTC action failed";
                        g_clear_error(&Error);
                    }
                    else if (Reply.ResultKey)
                    {
                        if (Structure)
                            gst_structure_get(Structure, Reply.ResultKey, GST_TYPE_WEBRTC_SESSION_DESCRIPTION,
                                &Reply.Description, nullptr);
                        if (!Reply.Description)
                            Reply.Error = "WebRTC produced no session description";
                    }
                    Reply.Done = true;
                },
                Data, [](gpointer Owned) { delete static_cast<std::shared_ptr<PromiseReply>*>(Owned); });
            g_signal_emit_by_name(Element, Name, Arguments..., Promise);
            gst_promise_unref(Promise);
            return Result;
        }

        GstElement* ParseBin(const std::string& Description, gboolean GhostUnlinkedPads = TRUE)
        {
            GError* Error = nullptr;
            auto Element =
                Object(gst_parse_bin_from_description(Description.c_str(), GhostUnlinkedPads, &Error));
            if (Error || !Element)
            {
                std::string Message = Error ? Error->message : "media pipeline construction failed";
                g_clear_error(&Error);
                throw std::runtime_error(Message);
            }
            return Element.release();
        }

        bool HasFactory(const char* Name)
        {
            return static_cast<bool>(Object(gst_element_factory_find(Name)));
        }

        std::string LongName(const char* Name)
        {
            auto Factory = Object(gst_element_factory_find(Name));
            const auto* Title = Factory
                ? gst_element_factory_get_metadata(Factory.get(), GST_ELEMENT_METADATA_LONGNAME)
                : nullptr;
            return Title ? Title : Name;
        }

        std::string SizeCaps(const VideoConfig& Config)
        {
            return ",width=" + std::to_string(Config.MaxWidth) +
                ",height=" + std::to_string(Config.MaxHeight) + ",framerate=" + std::to_string(Config.Fps) +
                "/1,pixel-aspect-ratio=1/1";
        }
#ifndef _WIN32
        // decodebin's autoplug-sort signal uses GValueArray. Keep registry rank order within each group.
        G_GNUC_BEGIN_IGNORE_DEPRECATIONS
        GValueArray* PreferHardware(GstElement*, GstPad*, GstCaps*, GValueArray* Factories, gpointer)
        {
            auto* Ordered = g_value_array_new(Factories->n_values);
            for (bool Hardware : {true, false})
            {
                for (guint I = 0; I < Factories->n_values; ++I)
                {
                    const auto* Value = &Factories->values[I];
                    auto* Factory = GST_ELEMENT_FACTORY(g_value_get_object(Value));
                    const bool Accelerated =
                        gst_element_factory_list_is_type(Factory, GST_ELEMENT_FACTORY_TYPE_HARDWARE);
                    if (Accelerated == Hardware)
                        g_value_array_append(Ordered, Value);
                }
            }
            return Ordered;
        }

        G_GNUC_END_IGNORE_DEPRECATIONS

        // A GL sink can wrap a GstBaseSink, and decodebin creates its concrete decoder after negotiation.
        GstElement* FindElementByType(GstElement* Root, GType Type)
        {
            if (g_type_is_a(G_OBJECT_TYPE(Root), Type))
                return GST_ELEMENT(gst_object_ref(Root));
            if (!GST_IS_BIN(Root))
                return nullptr;
            auto* Children = gst_bin_iterate_recurse(GST_BIN(Root));
            GValue Match = G_VALUE_INIT;
            const auto Found = gst_iterator_find_custom(
                Children,
                [](gconstpointer Item, gconstpointer Wanted)
                {
                    auto* Element = g_value_get_object(static_cast<const GValue*>(Item));
                    return g_type_is_a(G_OBJECT_TYPE(Element), *static_cast<const GType*>(Wanted)) ? 0 : 1;
                },
                &Match, &Type);
            gst_iterator_free(Children);
            if (!Found)
                return nullptr;
            auto* Element = GST_ELEMENT(g_value_dup_object(&Match));
            g_value_unset(&Match);
            return Element;
        }
#endif

    } // namespace

    bool ValidIceCandidate(std::string_view Text, IPv4 Peer, const IceConfig& Ice, LanPorts Ports)
    {
        if (Text.starts_with("candidate:"))
            Text.remove_prefix(10);
        if (Text.size() > 240 || std::ranges::any_of(Text, [](char C) { return C < 32 || C > 126; }))
            return false;
        std::istringstream Tokens{std::string(Text)};
        std::string Foundation, Component, Protocol, Priority, Address, Port, Typ, Kind, Extra;
        if (!(Tokens >> Foundation >> Component >> Protocol >> Priority >> Address >> Port >> Typ >> Kind))
            return false;
        unsigned Prio = 0, Number = 0;
        const auto Ip = IPv4::Parse(Address);
        if (Foundation.size() > 32 || Component != "1" || (Protocol != "UDP" && Protocol != "udp") ||
            !ParseNumber(Priority, Prio) || !Prio || !Ip || !AllowedIceAddress(*Ip, Peer, Ice) ||
            !ParseNumber(Port, Number) || Number < 1024 || Number > 65535 || Typ != "typ")
            return false;
        if (Ice.Route == MediaRoute::Lan &&
            (Kind != "host" || (Ports == LanPorts::Application && (Number < FirstMediaPort || Number > LastMediaPort))))
            return false;
        if (Ice.Route == MediaRoute::Internet && Kind != "host" && Kind != "srflx")
            return false;
        if ((Ice.Route == MediaRoute::TurnUdp || Ice.Route == MediaRoute::TurnTls) && Kind != "relay")
            return false;
        while (Tokens >> Extra)
        {
            std::string Value;
            unsigned Parsed = 0;
            if (!(Tokens >> Value))
                return false;
            if (Ice.Route != MediaRoute::Lan && Kind != "host" && Extra == "raddr")
            {
                if (!IPv4::Parse(Value))
                    return false;
            }
            else if (Ice.Route != MediaRoute::Lan && Kind != "host" && Extra == "rport")
            {
                if (!ParseNumber(Value, Parsed) || Parsed > 65535)
                    return false;
            }
            else if (Extra == "ufrag")
            {
                if (Value.empty() || Value.size() > 64)
                    return false;
            }
            else if ((Extra != "generation" && Extra != "network-id" && Extra != "network-cost") ||
                !ParseNumber(Value, Parsed))
            {
                return false;
            }
        }
        return true;
    }

    bool ValidHostCandidate(std::string_view Text, IPv4 Peer)
    {
        return ValidIceCandidate(Text, Peer, {});
    }

    void Initialize(const std::filesystem::path& Runtime)
    {
        std::call_once(Initialized,
            [&]
            {
#ifdef _WIN32
                struct NetworkRuntime
                {
                    NetworkRuntime()
                    {
                        WSADATA State{};
                        if (WSAStartup(MAKEWORD(2, 2), &State) != 0)
                            throw std::runtime_error("Winsock initialization failed");
                    }
                    ~NetworkRuntime()
                    {
                        WSACleanup();
                    }
                };
                static const NetworkRuntime Network;
                if (!Runtime.empty())
                {
                    const auto Plugins = Runtime / "lib" / "gstreamer-1.0";
                    if (!std::filesystem::is_directory(Plugins))
                        throw std::runtime_error("GStreamer plugin directory is missing");
                    SetEnvironmentVariableW(L"GST_PLUGIN_PATH", nullptr);
                    SetEnvironmentVariableW(L"GST_PLUGIN_PATH_1_0", nullptr);
                    SetEnvironmentVariableW(L"GST_PLUGIN_SYSTEM_PATH_1_0", Plugins.c_str());
                    SetEnvironmentVariableW(L"GST_REGISTRY_UPDATE", L"yes");
                    SetEnvironmentVariableW(L"GST_REGISTRY_FORK", L"no");
                    // The application directory supplies the matching DLLs. Do not load a user's global plugins.
                }
#else
        (void)Runtime; // Linux uses the system GStreamer registry and plugin search paths.
#endif
                GError* Error = nullptr;
                if (!gst_init_check(nullptr, nullptr, &Error))
                {
                    const std::string Message = Error ? Error->message : "GStreamer initialization failed";
                    g_clear_error(&Error);
                    throw std::runtime_error(Message);
                }
            });
    }

#ifdef _WIN32
    void PreloadVideoPlugins(bool Sending, std::stop_token Stop)
    {
        Initialize({});
        // 后台预热 D3D11、NVENC/NVDEC 与 WebRTC 传输插件，大幅削减首次连接首帧长尾延迟。
        for (const auto* Name : {"d3d11", "nvcodec", "webrtc", "nice", "dtls", "srtp", "sctp"})
        {
            if (Stop.stop_requested())
                return;
            auto Plugin = Object(gst_plugin_load_by_name(Name));
        }
        // 仅在无 NVENC 硬件编码器时预加载 mediafoundation：加载 NVIDIA MFT 会污染同进程内
        // nvd3d11*enc 的 NVENC 会话版本（NV_ENC_ERR_INVALID_VERSION）。
        const bool HasNvencEncoder = HasFactory("nvd3d11h264enc") || HasFactory("nvd3d11h265enc") ||
            HasFactory("nvd3d11av1enc");
        if (Sending && !Stop.stop_requested() && !HasNvencEncoder && HasFactory("mfh264enc"))
        {
            auto Plugin = Object(gst_plugin_load_by_name("mediafoundation"));
        }
    }

    bool SupportsVideoFormat(bool Sending, const VideoConfig& Video, bool PreferUnifiedNvenc)
    {
        Initialize({});
        const bool Av1 = Video.Codec == VideoCodec::Av1;
        const bool Hevc = Video.Codec == VideoCodec::Hevc;
        const bool TrueColor = Video.Chroma == VideoChroma::Yuv444;
        if (Av1 && (TrueColor || !HasFactory("av1parse") || !HasFactory(Sending ? "rtpav1pay" : "rtpav1depay")))
            return false;
        if (Hevc && (!HasFactory("h265parse") || !HasFactory(Sending ? "rtph265pay" : "rtph265depay")))
            return false;
        const bool NvencH264 = !Av1 && !Hevc && Sending && !Video.Software &&
            (TrueColor || UseNvencH264(PreferUnifiedNvenc));
        const auto* HardwareFactory = Av1 ? (Sending ? "nvd3d11av1enc" : "d3d11av1dec")
            : Hevc                        ? (Sending ? "nvd3d11h265enc"
                                            : TrueColor ? (HasFactory("nvh265dec") ? "nvh265dec" : "avdec_h265")
                                                        : (HasFactory("d3d11h265dec") ? "d3d11h265dec" : "nvh265dec"))
                                          : (Sending ? (NvencH264 ? "nvd3d11h264enc" : "mfh264enc")
                                            : TrueColor ? (HasFactory("nvh264dec") ? "nvh264dec" : "avdec_h264")
                                                        : "d3d11h264dec");
        const bool Hardware = Av1 || Hevc || TrueColor || (!Video.Software && HasFactory(HardwareFactory));
        auto Factory = Object(gst_element_factory_find(Hardware ? HardwareFactory
                : Sending                                       ? "openh264enc"
                                                                : "openh264dec"));
        if (!Factory)
            return false;
        const auto Direction = Sending ? GST_PAD_SINK : GST_PAD_SRC;
        const bool UsesSystemFallback =
            !Hardware || std::string_view(HardwareFactory).starts_with("avdec_");
        std::string Description;
        if (TrueColor)
        {
            const auto* Fmt = (Hevc && Video.Color == VideoColor::Hdr10) ? "Y444_16LE" : "Y444";
            Description = UsesSystemFallback
                ? std::string("video/x-raw,format=") + Fmt
                : std::string("video/x-raw(memory:D3D11Memory),format=") + Fmt;
        }
        else
        {
            Description = (Av1 || (Hevc && Video.Color == VideoColor::Hdr10))
                ? "video/x-raw(memory:D3D11Memory),format=P010_10LE"
                : Hardware ? "video/x-raw(memory:D3D11Memory),format=NV12"
                           : "video/x-raw,format=I420";
        }
        Description +=
            ",width=" + std::to_string(Video.MaxWidth) + ",height=" + std::to_string(Video.MaxHeight);
        if (Video.Fps)
            Description += ",framerate=" + std::to_string(Video.Fps) + "/1";
        const std::unique_ptr<GstCaps, decltype(&gst_caps_unref)> Requested(
            gst_caps_from_string(Description.c_str()), gst_caps_unref);
        if (!Requested)
            return false;
        for (auto* Entry = gst_element_factory_get_static_pad_templates(Factory.get()); Entry;
            Entry = Entry->next)
        {
            auto* Pad = static_cast<GstStaticPadTemplate*>(Entry->data);
            if (Pad->direction != Direction)
                continue;
            const std::unique_ptr<GstCaps, decltype(&gst_caps_unref)> Supported(
                gst_static_pad_template_get_caps(Pad), gst_caps_unref);
            if (Supported && gst_caps_can_intersect(Requested.get(), Supported.get()))
                return true;
        }
        return false;
    }

    bool SupportsAv1Video(bool Sending, unsigned Width, unsigned Height)
    {
        auto Video = AutomaticVideo;
        Video.Codec = VideoCodec::Av1;
        Video.MaxWidth = Width;
        Video.MaxHeight = Height;
        Video.Fps = 0;
        return SupportsVideoFormat(Sending, Video);
    }

    bool SupportsHevcVideo(bool Sending, unsigned Width, unsigned Height, bool TrueColor444)
    {
        auto Video = AutomaticVideo;
        Video.Codec = VideoCodec::Hevc;
        Video.MaxWidth = Width;
        Video.MaxHeight = Height;
        Video.Fps = 0;
        Video.Chroma = TrueColor444 ? VideoChroma::Yuv444 : VideoChroma::Yuv420;
        return SupportsVideoFormat(Sending, Video);
    }

    bool UseNvencH264(bool PreferUnifiedNvenc)
    {
        Initialize({});
        // 只要本机存在 NVENC D3D11 编码器就默认优先使用，显著降低编码延迟并支持无限 GOP 与超低延迟调优。
        (void)PreferUnifiedNvenc;
        return HasFactory("nvd3d11h264enc");
    }

    bool SupportsSystemAudio(bool Sending)
    {
        Initialize({});
        return HasFactory("audioconvert") && HasFactory("audioresample") &&
            (Sending ? HasFactory("wasapi2src") && HasFactory("opusenc") && HasFactory("rtpopuspay")
                     : HasFactory("wasapi2sink") && HasFactory("opusdec") && HasFactory("rtpopusdepay"));
    }
#else
    void PreloadVideoPlugins(bool, std::stop_token)
    {
        Initialize({});
    }

    bool SupportsAv1Video(bool, unsigned, unsigned)
    {
        return false;
    }

    bool SupportsHevcVideo(bool, unsigned, unsigned, bool)
    {
        return false;
    }

    bool SupportsSystemAudio(bool)
    {
        return false;
    }
#endif

    struct Endpoint::EndpointState
    {
        explicit EndpointState(media::Options Config)
            : Options(std::move(Config)), TargetKbps(Options.Video.Kbps),
              DesiredKbps(Options.Video.Kbps), DesiredFps(std::max(1u, Options.Video.Fps))
        {
        }

        media::Options Options;
        GstElement* Pipeline = nullptr;
        GstElement* Rtc = nullptr;
        GstElement* Video = nullptr;
        GstElement* MediaElement = nullptr;
        GstElement* Encoded = nullptr;
        GstElement* Sink = nullptr;
        std::unique_ptr<GstCaps, decltype(&gst_caps_unref)> LastCaps{nullptr, gst_caps_unref};
        std::string CapsText;
        unsigned CapsWidth = 0, CapsHeight = 0;
        GstPad* RequestPad = nullptr;
        GstElement* Audio = nullptr;
        GstElement* AudioOutput = nullptr;
        GstPad* AudioRequestPad = nullptr;
        std::shared_ptr<PromiseReply> Reply;
        std::shared_ptr<PromiseReply> CloseReply;
        enum class Job
        {
            None,
            RemoteOffer,
            RemoteAnswer,
            CreateOffer,
            CreateAnswer,
            LocalSet
        } Job = Job::None;
        bool LocalSet = false;
        bool RequestedKeyframe = false;
        mutable std::mutex Mutex;
        GstWebRTCDataChannel* Channel = nullptr;
        GstWebRTCDataChannel* MotionChannel = nullptr;
        std::atomic<bool> ChannelIsOpen{false};
        std::atomic<bool> MotionIsOpen{false};
        std::mutex InputMutex;
        // Each reliable packet advances the pointer epoch, including ordinary v1 input packets.
        std::uint32_t InputEpoch = 0, MotionSequence = 0;
        std::optional<Input> UnconfirmedPointer;

        struct QueuedMotion
        {
            std::uint32_t Epoch;
            Input Event;
        };

        std::optional<QueuedMotion> PendingMotion;
        bool InputClosed = false;
        std::atomic<bool> Stopping{false};
        std::atomic<bool> LinkError{false};
        std::atomic_bool DesiredCursorCapture{true};
        std::atomic<std::uint64_t> Frames{0}, RtpBytes{0};
        std::atomic<std::uint64_t> AudioBuffers{0};
        std::atomic<Clock::duration::rep> FirstFrameTick{0};
        std::atomic<Clock::duration::rep> CaptureTick{0}, KeyframeTick{0}, RtpTick{0}, DecodeTick{0};
        std::atomic<std::uint64_t> CaptureFrames{0};
        std::atomic<std::uint64_t> CodecFrames{0};
        static constexpr std::size_t RecentFrameRing = 32;
        std::array<std::atomic<std::int64_t>, RecentFrameRing> RecentFrameUs{};
        std::atomic<std::uint64_t> RecentFrameWrite{0};
        std::atomic<std::int64_t> LastRecordedFrameUs{0};
        std::atomic<std::int64_t> LastActivityNotifyUs{0};
        std::atomic<bool> InActiveBurst{false};

        void RecordActiveFrameTime(bool NotifyUi) noexcept
        {
            const auto NowUs = std::chrono::duration_cast<std::chrono::microseconds>(
                Clock::now().time_since_epoch()).count();
            const auto PrevFrameUs = LastRecordedFrameUs.exchange(NowUs, std::memory_order_acq_rel);
            const auto Slot = RecentFrameWrite.fetch_add(1, std::memory_order_relaxed) % RecentFrameRing;
            RecentFrameUs[Slot].store(NowUs, std::memory_order_release);
            if (NotifyUi && Options.OnFrameActivity)
            {
                const bool IsBurstFrame =
                    PrevFrameUs > 0 && NowUs >= PrevFrameUs && (NowUs - PrevFrameUs) <= 150'000;
                const bool BurstJustStarted =
                    IsBurstFrame && !InActiveBurst.exchange(true, std::memory_order_acq_rel);
                if (!IsBurstFrame)
                    InActiveBurst.store(false, std::memory_order_release);
                // 点击/动作第 1 帧到达时 BurstCount=1，帧率尚未跃升，绝不消耗节流额度；
                // 第 2 帧在 <=150ms 内到达（BurstJustStarted）时零节流立即唤醒遥测，实现 <30ms 点击瞬响 HUD！
                if (BurstJustStarted)
                {
                    LastActivityNotifyUs.store(NowUs, std::memory_order_release);
                    try
                    {
                        Options.OnFrameActivity();
                    }
                    catch (...)
                    {
                    }
                }
                else if (IsBurstFrame)
                {
                    auto Prev = LastActivityNotifyUs.load(std::memory_order_relaxed);
                    if (NowUs - Prev >= 33'000 &&
                        LastActivityNotifyUs.compare_exchange_strong(Prev, NowUs, std::memory_order_acq_rel))
                    {
                        try
                        {
                            Options.OnFrameActivity();
                        }
                        catch (...)
                        {
                        }
                    }
                }
            }
        }

        double ComputeActiveFps() const noexcept
        {
            const auto NowUs = std::chrono::duration_cast<std::chrono::microseconds>(
                Clock::now().time_since_epoch()).count();
            std::array<std::int64_t, RecentFrameRing> Samples{};
            std::size_t TotalIn1s = 0;
            for (const auto& Entry : RecentFrameUs)
            {
                const auto Ts = Entry.load(std::memory_order_acquire);
                if (Ts > 0 && NowUs >= Ts && NowUs - Ts <= 1'000'000)
                {
                    Samples[TotalIn1s++] = Ts;
                }
            }
            if (TotalIn1s == 0)
                return 0.0;
            std::sort(Samples.begin(), Samples.begin() + static_cast<std::ptrdiff_t>(TotalIn1s));
            const std::int64_t Newest = Samples[TotalIn1s - 1];
            // 仅在最近 350ms 内存在连续活动突发（相邻帧间隔 <= 150ms，彻底隔离 500ms 静止保活帧污染）时计算瞬时活动帧率；
            // 支持 2 帧点击短突发即刻响应，并在停止动作 350ms 后平滑回落到 1 秒真实滑窗帧数（静屏稳定显示 2 fps 不闪烁）。
            if (NowUs - Newest <= 350'000 && TotalIn1s >= 2)
            {
                std::size_t BurstStart = TotalIn1s - 1;
                while (BurstStart > 0)
                {
                    const auto Gap = Samples[BurstStart] - Samples[BurstStart - 1];
                    if (Gap <= 0 || Gap > 150'000 || (Newest - Samples[BurstStart - 1]) > 300'000)
                        break;
                    --BurstStart;
                }
                const std::size_t BurstCount = TotalIn1s - BurstStart;
                if (BurstCount >= 2)
                {
                    const double SpanSec =
                        static_cast<double>(Newest - Samples[BurstStart]) / 1'000'000.0;
                    if (SpanSec >= 0.002)
                        return std::clamp(static_cast<double>(BurstCount - 1) / SpanSec, 1.0, 240.0);
                }
            }
            return static_cast<double>(TotalIn1s);
        }
        std::uint32_t PendingCaptureSize = 0;
        std::atomic<std::uint32_t> CaptureFrameSize{0};
        std::string Backend;
#ifdef _WIN32
        GstElement* DesktopSource = nullptr;
        bool HasCaptureApi = false;
        bool CursorCaptured = true;
#endif
        std::string Device;
#ifdef _WIN32
        // 整个媒体会话期间保持 1ms 系统定时器精度，消除 DirectLan/Win32 事件唤醒 15.625ms 量化抖动。
        ScopedHighResTimer HighResTimer;
        std::unique_ptr<WgcCapture> NativeCapture;
        std::unique_ptr<DirectLanTransport> DirectTransport;
        GstElement* DirectAppElement = nullptr;
        HANDLE DirectSampleEvent = nullptr;
        std::jthread DirectWorker;
        std::mutex DirectPeerMutex;
        std::optional<Address> PendingDirectPeer;
        std::atomic<bool> DirectPeerReady{false};
        std::atomic<bool> DirectForceKeyframe{false};
        std::atomic<std::uint64_t> DirectDropped{0};
#else
        std::unique_ptr<GstWebRTCRTPTransceiver, decltype(&g_object_unref)> ReceiveTransceiver{nullptr,
            g_object_unref};
        std::binary_semaphore InputChannelClosed{0};
#endif
        std::mutex BitrateMutex;
        std::atomic<unsigned> TargetKbps{0};
        std::atomic<unsigned> DesiredKbps{0};
        std::atomic<unsigned> DesiredFps{60};
        bool BitrateInBps = false;
        std::atomic<unsigned> AvailableBps{0};
        std::shared_ptr<NetworkMeasurements> NetworkStats = std::make_shared<NetworkMeasurements>();
        std::uint64_t LastSampledLost = 0;
        Clock::time_point NextStats{};
#ifdef _WIN32
        unsigned ReceiveWidthLimit = 0, ReceiveHeightLimit = 0;
        std::uint32_t PendingFrameSize = 0;
        std::atomic<std::uint32_t> ReceivedFrameSize{0};
        std::mutex RecordMutex;
        GstElement* RecordPipeline = nullptr;
        GstElement* RecordSrc = nullptr;
        std::atomic<bool> RecordingActive{false};
        bool RecordWaitKeyframe = true;
        GstClockTime RecordBasePts = GST_CLOCK_TIME_NONE;
        Clock::time_point RecordLastPli{};
        Clock::time_point RecordStartedAt{};
        std::atomic<unsigned> RecordPliCount{1};
        GstBuffer* LastKeyframeBuf = nullptr;

        void StopRecordingInternal()
        {
            GstElement* Pipe = nullptr;
            GstElement* Src = nullptr;
            {
                std::scoped_lock Lock(RecordMutex);
                RecordingActive.store(false, std::memory_order_release);
                Pipe = std::exchange(RecordPipeline, nullptr);
                Src = std::exchange(RecordSrc, nullptr);
                RecordWaitKeyframe = true;
                RecordBasePts = GST_CLOCK_TIME_NONE;
            }
            if (Src)
            {
                gst_app_src_end_of_stream(GST_APP_SRC(Src));
                gst_object_unref(Src);
            }
            if (Pipe)
            {
                auto Bus = Object(gst_element_get_bus(Pipe));
                if (Bus)
                {
                    if (auto* Msg = gst_bus_timed_pop_filtered(Bus.get(), 1500 * GST_MSECOND,
                            static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR)))
                    {
                        gst_message_unref(Msg);
                    }
                }
                gst_element_set_state(Pipe, GST_STATE_NULL);
                gst_object_unref(Pipe);
            }
        }

        void ObserveEncodedBuffer(GstBuffer* Buffer)
        {
            // 未录屏时零锁零拷贝直接返回，彻底消除每个 IDR 关键帧在实时解码线程上的 gst_buffer_copy 与锁争用
            if (!Buffer || !RecordingActive.load(std::memory_order_acquire))
                return;
            PushRecordedBuffer(Buffer);
        }

        void PushRecordedBuffer(GstBuffer* Buffer)
        {
            if (!Buffer || !RecordingActive.load(std::memory_order_acquire))
                return;
            bool NeedPli = false;
            {
                std::scoped_lock Lock(RecordMutex);
                if (!RecordSrc)
                    return;
                const bool IsDelta = GST_BUFFER_FLAG_IS_SET(Buffer, GST_BUFFER_FLAG_DELTA_UNIT);
                if (RecordWaitKeyframe)
                {
                    if (IsDelta)
                    {
                        const auto Now = Clock::now();
                        if (RecordLastPli == Clock::time_point{} ||
                            Now - RecordLastPli >= std::chrono::milliseconds(250))
                        {
                            RecordLastPli = Now;
                            NeedPli = true;
                        }
                    }
                    else
                    {
                        RecordWaitKeyframe = false;
                        RecordStartedAt = Clock::now();
                    }
                }
                if (!RecordWaitKeyframe)
                {
                    auto* Copy = gst_buffer_copy(Buffer);
                    if (Copy)
                    {
                        const auto ElapsedNs = static_cast<GstClockTime>(
                            std::chrono::duration_cast<std::chrono::nanoseconds>(
                                Clock::now() - RecordStartedAt).count());
                        const GstClockTime Pts = (RecordBasePts == GST_CLOCK_TIME_NONE || ElapsedNs > RecordBasePts)
                            ? ElapsedNs
                            : RecordBasePts + GST_MSECOND;
                        RecordBasePts = Pts;
                        GST_BUFFER_PTS(Copy) = Pts;
                        GST_BUFFER_DTS(Copy) = Pts;
                        GST_BUFFER_DURATION(Copy) =
                            GST_SECOND / std::max(1u, Options.Video.Fps ? Options.Video.Fps : 60u);
                        gst_app_src_push_buffer(GST_APP_SRC(RecordSrc), Copy);
                    }
                }
            }
            if (NeedPli && MediaElement)
            {
                if (auto DecSink = Object(gst_element_get_static_pad(MediaElement, "sink")))
                {
                    const auto PliSeq = RecordPliCount.fetch_add(1, std::memory_order_relaxed);
                    gst_pad_push_event(DecSink.get(),
                        gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, PliSeq));
                }
            }
        }

        bool CanChangeVideoFormat() const
        {
            return Options.Sending && !Options.CaptureHdr && !Options.Video.VirtualDisplay;
        }

        std::string RawVideoCaps(const VideoConfig& Config) const
        {
            const bool TrueColor = Config.Chroma == VideoChroma::Yuv444;
            const auto* Format = TrueColor
                ? (Config.Codec == VideoCodec::Hevc && Config.Color == VideoColor::Hdr10 ? "Y444_16LE" : "Y444")
                : (Config.Codec == VideoCodec::Av1 ||
                      (Config.Codec == VideoCodec::Hevc && Config.Color == VideoColor::Hdr10))
                ? "P010_10LE"
                : "NV12";
            const auto* Color = Config.Color == VideoColor::Hdr10 ? "bt2100-pq" : "bt709";
            return std::string("video/x-raw(memory:D3D11Memory),format=") + Format + ",colorimetry=" + Color +
                SizeCaps(Config);
        }
#endif

        static void MarkFirst(std::atomic<Clock::duration::rep>& Tick)
        {
            if (Tick.load(std::memory_order_relaxed))
                return;
            Clock::duration::rep Missing = 0;
            Tick.compare_exchange_strong(Missing, Clock::now().time_since_epoch().count(),
                std::memory_order_relaxed);
        }

        static void WatchFirst(GstElement* Element, const char* Name, std::atomic<Clock::duration::rep>& Tick)
        {
            auto Pad = Object(gst_element_get_static_pad(Element, Name));
            gst_pad_add_probe(
                Pad.get(), GST_PAD_PROBE_TYPE_BUFFER,
                +[](GstPad*, GstPadProbeInfo*, gpointer Data)
                {
                    MarkFirst(*static_cast<std::atomic<Clock::duration::rep>*>(Data));
                    return GST_PAD_PROBE_REMOVE;
                },
                &Tick, nullptr);
        }

        void WatchCodec(GstElement* Element, const char* Name)
        {
            auto Pad = Object(gst_element_get_static_pad(Element, Name));
            gst_pad_add_probe(
                Pad.get(), GST_PAD_PROBE_TYPE_BUFFER,
                +[](GstPad*, GstPadProbeInfo*, gpointer Data)
                {
                    auto& Self = *static_cast<EndpointState*>(Data);
#ifdef _WIN32
                    ElevateMediaThreadPriority();
#endif
                    if (Self.CodecFrames.fetch_add(1, std::memory_order_relaxed) == 0 &&
                        !Self.Options.Sending)
                        MarkFirst(Self.DecodeTick);
                    return GST_PAD_PROBE_OK;
                },
                this, nullptr);
        }

        static std::uint32_t FrameSizeFromCaps(GstEvent* Event)
        {
            GstCaps* Caps = nullptr;
            gst_event_parse_caps(Event, &Caps);
            if (!Caps || !gst_caps_get_size(Caps))
                return 0;
            const auto* Format = gst_caps_get_structure(Caps, 0);
            gint Width = 0, Height = 0;
            gst_structure_get_int(Format, "width", &Width);
            gst_structure_get_int(Format, "height", &Height);
            if (Width <= 0 || Width > 65535 || Height <= 0 || Height > 65535)
                return 0;
            return (static_cast<std::uint32_t>(Width) << 16) | static_cast<std::uint32_t>(Height);
        }

        void WatchCapture(GstElement* Capture)
        {
            auto Pad = Object(gst_element_get_static_pad(Capture, "src"));
            const auto Mask =
                static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM);
            gst_pad_add_probe(
                Pad.get(), Mask,
                +[](GstPad*, GstPadProbeInfo* Info, gpointer Data)
                {
                    auto& Self = *static_cast<EndpointState*>(Data);
                    if (GST_PAD_PROBE_INFO_TYPE(Info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM)
                    {
                        auto* Event = GST_PAD_PROBE_INFO_EVENT(Info);
                        if (GST_EVENT_TYPE(Event) == GST_EVENT_CAPS)
                            Self.PendingCaptureSize = FrameSizeFromCaps(Event);
                    }
                    else
                    {
                        if (Self.Options.CaptureAllowed && !Self.Options.CaptureAllowed())
                        {
                            return GST_PAD_PROBE_DROP;
                        }
#ifdef _WIN32
                        ElevateMediaThreadPriority();
#endif
                        MarkFirst(Self.CaptureTick);
                        Self.CaptureFrameSize.store(Self.PendingCaptureSize, std::memory_order_relaxed);
                        Self.CaptureFrames.fetch_add(1, std::memory_order_release);
                    }
                    return GST_PAD_PROBE_OK;
                },
                this, nullptr);
        }

        void Watch(GstElement* Element, const char* Name, bool Bytes)
        {
            auto Pad = Object(gst_element_get_static_pad(Element, Name));
            auto Mask = GST_PAD_PROBE_TYPE_BUFFER;
            if (Bytes)
                Mask = static_cast<GstPadProbeType>(Mask | GST_PAD_PROBE_TYPE_BUFFER_LIST);
#ifdef _WIN32
            if (!Bytes && !Options.Sending)
                Mask = static_cast<GstPadProbeType>(Mask | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM);
#endif
            auto Callback = Bytes ? +[](GstPad*, GstPadProbeInfo* Info, gpointer Data) {
            auto& Self = *static_cast<EndpointState*>(Data);
            const auto Length = (GST_PAD_PROBE_INFO_TYPE(Info) & GST_PAD_PROBE_TYPE_BUFFER_LIST) ?
                gst_buffer_list_calculate_size(GST_PAD_PROBE_INFO_BUFFER_LIST(Info)) :
                gst_buffer_get_size(GST_PAD_PROBE_INFO_BUFFER(Info));
            if (!Self.RtpBytes.fetch_add(Length, std::memory_order_relaxed)) MarkFirst(Self.RtpTick);
            return GST_PAD_PROBE_OK;
        } : +[](GstPad*, GstPadProbeInfo* Info, gpointer Data) {
            auto& Self = *static_cast<EndpointState*>(Data);
#ifdef _WIN32
            if (GST_PAD_PROBE_INFO_TYPE(Info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
                auto* Event = GST_PAD_PROBE_INFO_EVENT(Info);
                if (GST_EVENT_TYPE(Event) == GST_EVENT_CAPS) Self.PendingFrameSize = FrameSizeFromCaps(Event);
                return GST_PAD_PROBE_OK;
            }
            if (!Self.Options.Sending) {
                ElevateMediaThreadPriority();
                Self.RecordActiveFrameTime(true);
                Self.ReceivedFrameSize.store(Self.PendingFrameSize, std::memory_order_relaxed);
                MarkFirst(Self.FirstFrameTick);
                Self.Frames.fetch_add(1, std::memory_order_relaxed);
                return GST_PAD_PROBE_OK;
            }
            ElevateMediaThreadPriority();
#endif
            Self.RecordActiveFrameTime(false);
            MarkFirst(Self.FirstFrameTick);
            if (Self.Options.Sending && !Self.KeyframeTick.load(std::memory_order_relaxed)) {
                const auto* Buffer = GST_PAD_PROBE_INFO_BUFFER(Info);
                if (!GST_BUFFER_FLAG_IS_SET(Buffer, GST_BUFFER_FLAG_DELTA_UNIT)) MarkFirst(Self.KeyframeTick);
            }
            Self.Frames.fetch_add(1, std::memory_order_relaxed);
            return GST_PAD_PROBE_OK;
        };
            gst_pad_add_probe(Pad.get(), Mask, Callback, this, nullptr);
        }

        void LinkSender(GstElement* Branch, GstPad*& Requested)
        {
            auto Output = Object(gst_element_get_static_pad(Branch, "src"));
            Requested = gst_element_request_pad_simple(Rtc, "sink_%u");
            if (!Requested || gst_pad_link(Output.get(), Requested) != GST_PAD_LINK_OK)
            {
                throw std::runtime_error("cannot link sender to WebRTC");
            }
            GstWebRTCRTPTransceiver* Raw = nullptr;
            g_object_get(Requested, "transceiver", &Raw, nullptr);
            auto Transceiver = Gobject(Raw);
            if (!Transceiver)
                throw std::runtime_error("missing sender transceiver");
            g_object_set(Transceiver.get(), "direction", GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_SENDONLY,
                nullptr);
        }

#ifdef _WIN32
        static constexpr std::size_t DirectChunkHeaderSize = 8;
        // 32 KiB 分块（约 24 个 1400B 分片 = 2 次 12 包 USO 批发），杜绝百兆网口/Wi-Fi 6 单帧大突发灌爆路由器缓冲。
        static constexpr std::size_t DirectMaxChunkPayload = 32000;

        void StartDirectSenderWorker()
        {
            if (!DirectTransport || !DirectAppElement)
                return;
            if (!DirectSampleEvent)
                DirectSampleEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (DirectSampleEvent)
            {
                GstAppSinkCallbacks Callbacks{};
                Callbacks.new_sample = +[](GstAppSink*, gpointer User) -> GstFlowReturn
                {
                    ElevateMediaThreadPriority();
                    if (User)
                        SetEvent(static_cast<HANDLE>(User));
                    return GST_FLOW_OK;
                };
                gst_app_sink_set_callbacks(GST_APP_SINK(DirectAppElement), &Callbacks, DirectSampleEvent, nullptr);
            }
            DirectWorker = std::jthread(
                [this](std::stop_token Stop)
                {
                    BoostGamingThreadPriority();
                    std::uint32_t AuId = 0;
                    std::uint32_t ChunkSeq = 0;
                    std::vector<std::uint8_t> ChunkScratch;
                    ChunkScratch.reserve(DirectChunkHeaderSize + DirectMaxChunkPayload);
                    double MinRttMs = 999.0;
                    auto MinRttSince = Clock::now();
                    unsigned LastDesiredKbps = std::clamp(DesiredKbps.load(std::memory_order_acquire), 5000u, 500000u);
                    unsigned BbrKbps = LastDesiredKbps;
                    auto LastBbrChange = Clock::time_point{};
                    auto LastSenderKeyframe = Clock::time_point{};
                    unsigned CleanWindows = 0;
                    unsigned InflateWindows = 0;
                    const auto ServiceControl = [&]()
                    {
                        const auto NowCtrl = Clock::now();
                        {
                            std::optional<Address> NextPeer;
                            {
                                std::scoped_lock Lock(DirectPeerMutex);
                                NextPeer = std::exchange(PendingDirectPeer, std::nullopt);
                            }
                            if (NextPeer)
                            {
                                DirectTransport->SetPeer(*NextPeer);
                                DirectPeerReady.store(true, std::memory_order_release);
                                DirectForceKeyframe.store(true, std::memory_order_release);
                            }
                        }
                        DirectTransport->PollControl(64);
                        if (DirectTransport->ConsumeKeyframeRequest())
                            DirectForceKeyframe.store(true, std::memory_order_release);
                        if (const auto Fb = DirectTransport->ConsumeFeedback())
                        {
                            const unsigned MaxTarget =
                                std::clamp(DesiredKbps.load(std::memory_order_acquire), 5000u, 500000u);
                            if (MaxTarget != LastDesiredKbps)
                            {
                                LastDesiredKbps = MaxTarget;
                                BbrKbps = MaxTarget;
                                LastBbrChange = NowCtrl;
                            }
                            const unsigned FloorKbps =
                                std::clamp(MaxTarget / 4u, 8000u, std::min(60000u, MaxTarget));
                            BbrKbps = std::min(BbrKbps, MaxTarget);
                            const double RttMs = static_cast<double>(Fb->RttUs) / 1000.0;
                            // 15 秒滑动重置 MinRttMs，防止早期极低 RTT 样本导致无线路由轻度漂移后永久误判拥塞
                            if (NowCtrl - MinRttSince >= std::chrono::seconds(15) && RttMs > 0.05)
                            {
                                MinRttMs = RttMs;
                                MinRttSince = NowCtrl;
                            }
                            else if (RttMs > 0.05 && RttMs < MinRttMs)
                            {
                                MinRttMs = RttMs;
                                MinRttSince = NowCtrl;
                            }
                            const auto ApplyBbrRate = [&](unsigned Candidate)
                            {
                                const unsigned Cur = TargetKbps.load(std::memory_order_relaxed);
                                const unsigned Diff = Candidate > Cur ? (Candidate - Cur) : (Cur - Candidate);
                                const bool Significant = Cur == 0 || Diff * 20u >= Cur; // >=5% 滞回避免频繁重构 NVENC
                                const bool Cooled = LastBbrChange == Clock::time_point{} ||
                                    NowCtrl - LastBbrChange >= std::chrono::milliseconds(500);
                                if (Significant && Cooled)
                                {
                                    SetBitrate(Candidate);
                                    LastBbrChange = NowCtrl;
                                }
                            };
                            const double InflateLimit = std::max(MinRttMs + 8.0, MinRttMs * 3.0);
                            const double CleanLimit = std::max(MinRttMs + 3.5, MinRttMs * 2.0);
                            if (Fb->DeltaDropped > 0)
                            {
                                CleanWindows = 0;
                                InflateWindows = 0;
                                const unsigned Anchor =
                                    (Fb->RxKbps >= FloorKbps && Fb->RxKbps >= (BbrKbps / 2u))
                                    ? std::min(BbrKbps, Fb->RxKbps)
                                    : BbrKbps;
                                BbrKbps = std::max(FloorKbps, (Anchor * 85u) / 100u);
                                ApplyBbrRate(BbrKbps);
                            }
                            else if (RttMs > InflateLimit && MinRttMs < 100.0)
                            {
                                CleanWindows = 0;
                                if (++InflateWindows >= 2)
                                {
                                    InflateWindows = 0;
                                    BbrKbps = std::max(FloorKbps, (BbrKbps * 88u) / 100u);
                                    ApplyBbrRate(BbrKbps);
                                }
                            }
                            else if (RttMs <= CleanLimit || MinRttMs >= 100.0)
                            {
                                InflateWindows = 0;
                                ++CleanWindows;
                                if (CleanWindows >= 2 && BbrKbps < MaxTarget)
                                {
                                    BbrKbps = std::min(MaxTarget, (BbrKbps * 112u) / 100u + 6000u);
                                    ApplyBbrRate(BbrKbps);
                                }
                            }
                            else
                            {
                                InflateWindows = 0;
                            }
                        }
                        if (DirectForceKeyframe.load(std::memory_order_acquire) && MediaElement &&
                            (LastSenderKeyframe == Clock::time_point{} ||
                                NowCtrl - LastSenderKeyframe >= std::chrono::milliseconds(60)))
                        {
                            DirectForceKeyframe.store(false, std::memory_order_release);
                            LastSenderKeyframe = NowCtrl;
                            if (auto OutPad = Object(gst_element_get_static_pad(MediaElement, "src")))
                            {
                                gst_pad_send_event(OutPad.get(),
                                    gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 0));
                            }
                            if (NativeCapture)
                                NativeCapture->ReplayLastFrame();
                        }
                    };
                    while (!Stop.stop_requested() && !Stopping.load(std::memory_order_acquire))
                    {
                        ServiceControl();
                        GstSample* Sample = gst_app_sink_try_pull_sample(GST_APP_SINK(DirectAppElement), 0);
                        if (!Sample)
                        {
                            (void)DirectTransport->WaitReadableOrEvent(DirectSampleEvent, 15);
                            continue;
                        }
                        do
                        {
                            GstBuffer* Buffer = gst_sample_get_buffer(Sample);
                            if (Buffer && DirectPeerReady.load(std::memory_order_acquire))
                            {
                                GstMapInfo Map{};
                                if (gst_buffer_map(Buffer, &Map, GST_MAP_READ))
                                {
                                    const bool IsKeyframe =
                                        !GST_BUFFER_FLAG_IS_SET(Buffer, GST_BUFFER_FLAG_DELTA_UNIT);
                                    const std::uint32_t NowUs = static_cast<std::uint32_t>(
                                        std::chrono::duration_cast<std::chrono::microseconds>(
                                            Clock::now().time_since_epoch())
                                            .count());
                                    const std::size_t TotalBytes = Map.size;
                                    const std::size_t ChunkCount = std::max<std::size_t>(
                                        1, (TotalBytes + DirectMaxChunkPayload - 1) / DirectMaxChunkPayload);
                                    if (ChunkCount <= 255 && TotalBytes > 0)
                                    {
                                        ++AuId;
                                        const unsigned FecPct = IsKeyframe ? 20u : 12u;
                                        // 局域网彻底禁用逐块 SetWaitableTimer（Windows 最低 500us 量化会导致 4K 帧睡 16~32ms 且污染 Ping RTT），
                                        // 并在大帧发送间隙穿插 PollControl(8) 保证 Ping->Pong 亚毫秒直返！
                                        for (std::size_t Idx = 0; Idx < ChunkCount; ++Idx)
                                        {
                                            if (Idx > 0 && (Idx & 1u) == 0 && ChunkCount >= 4)
                                                DirectTransport->PollControl(8);
                                            const std::size_t Offset = Idx * DirectMaxChunkPayload;
                                            const std::size_t Len = std::min(DirectMaxChunkPayload, TotalBytes - Offset);
                                            ChunkScratch.resize(DirectChunkHeaderSize + Len);
                                            ChunkScratch[0] = static_cast<std::uint8_t>((AuId >> 24) & 0xFFu);
                                            ChunkScratch[1] = static_cast<std::uint8_t>((AuId >> 16) & 0xFFu);
                                            ChunkScratch[2] = static_cast<std::uint8_t>((AuId >> 8) & 0xFFu);
                                            ChunkScratch[3] = static_cast<std::uint8_t>(AuId & 0xFFu);
                                            ChunkScratch[4] = static_cast<std::uint8_t>(Idx & 0xFFu);
                                            ChunkScratch[5] = static_cast<std::uint8_t>(ChunkCount & 0xFFu);
                                            ChunkScratch[6] = IsKeyframe ? 1u : 0u;
                                            ChunkScratch[7] = 0u;
                                            std::memcpy(ChunkScratch.data() + DirectChunkHeaderSize,
                                                Map.data + Offset, Len);
                                            (void)DirectTransport->SendVideoFrame(++ChunkSeq, ChunkScratch,
                                                IsKeyframe, NowUs, FecPct);
                                        }
                                        const auto TotalSent = DirectTransport->BytesSent();
                                        const auto Prev = RtpBytes.exchange(TotalSent, std::memory_order_relaxed);
                                        if (!Prev && TotalSent)
                                            MarkFirst(RtpTick);
                                    }
                                    gst_buffer_unmap(Buffer, &Map);
                                }
                            }
                            gst_sample_unref(Sample);
                            ServiceControl();
                            Sample = Stopping.load(std::memory_order_acquire)
                                ? nullptr
                                : gst_app_sink_try_pull_sample(GST_APP_SINK(DirectAppElement), 0);
                        } while (Sample);
                    }
                });
        }

        void StartDirectReceiverWorker()
        {
            if (!DirectTransport || !DirectAppElement)
                return;
            if (!DirectSampleEvent)
                DirectSampleEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            DirectWorker = std::jthread(
                [this](std::stop_token Stop)
                {
                    BoostGamingThreadPriority();
                    struct AuSlot
                    {
                        bool Active = false;
                        std::uint32_t AuId = 0;
                        bool IsKeyframe = false;
                        std::size_t ExpectedChunks = 0;
                        std::size_t ReceivedChunks = 0;
                        Clock::time_point FirstSeen{};
                        std::vector<std::vector<std::uint8_t>> Parts;
                        std::vector<bool> PartPresent;
                    };
                    std::array<AuSlot, 4> AuSlots{};
                    AssembledVideoFrame Chunk;
                    std::uint32_t LastPushedAuId = 0;
                    bool HasPushedAu = false;
                    std::vector<std::uint8_t> Merged;
                    Merged.reserve(256 * 1024);
                    std::uint64_t LastTransportDrops = 0;
                    std::uint64_t LastFbDrops = 0;
                    std::uint64_t LastFbBytes = 0;
                    auto LastFbTime = Clock::now();
                    auto NextPing = Clock::now();
                    auto LastKeyframeReq = Clock::time_point{};
                    bool GotKeyframe = false;

                    const auto RequestKeyframeNow = [&]()
                    {
                        DirectForceKeyframe.store(true, std::memory_order_release);
                        if (DirectSampleEvent)
                            SetEvent(DirectSampleEvent);
                    };

                    const auto PushAu = [&](std::uint32_t AuId, const std::uint8_t* Data, std::size_t Size,
                                            bool IsKeyframe)
                    {
                        if (!Size || Stopping.load(std::memory_order_acquire))
                            return;
                        if (HasPushedAu && !NewerSequence(AuId, LastPushedAuId))
                            return;
                        // 接收端检测 100% 丢失的单块 P 帧空洞或上游积压 >=4 帧，立即拒收断链 P 帧并极速重请 IDR（杜绝花屏与队列膨胀）
                        const bool Gap = HasPushedAu && !IsKeyframe && (AuId != LastPushedAuId + 1u);
                        const auto Backlog = gst_app_src_get_current_level_buffers(GST_APP_SRC(DirectAppElement));
                        if (!IsKeyframe && (Gap || Backlog >= 4))
                        {
                            GotKeyframe = false;
                            DirectDropped.fetch_add(1, std::memory_order_relaxed);
                            RequestKeyframeNow();
                            return;
                        }
                        if (!GotKeyframe)
                        {
                            if (!IsKeyframe)
                            {
                                RequestKeyframeNow();
                                return;
                            }
                            GotKeyframe = true;
                        }
                        if (IsKeyframe)
                        {
                            // 已收到新的完整关键帧，立即清除旧的待发 IDR 请求防止后续多余重发
                            DirectForceKeyframe.store(false, std::memory_order_release);
                        }
                        GstBuffer* Buf = gst_buffer_new_allocate(nullptr, Size, nullptr);
                        if (!Buf)
                            return;
                        gst_buffer_fill(Buf, 0, Data, Size);
                        if (!IsKeyframe)
                            GST_BUFFER_FLAG_SET(Buf, GST_BUFFER_FLAG_DELTA_UNIT);
                        else if (Gap)
                            GST_BUFFER_FLAG_SET(Buf, GST_BUFFER_FLAG_DISCONT);
                        const auto Flow = gst_app_src_push_buffer(GST_APP_SRC(DirectAppElement), Buf);
                        if (Flow != GST_FLOW_OK && !Stopping.load(std::memory_order_acquire))
                            RequestKeyframeNow();
                        LastPushedAuId = AuId;
                        HasPushedAu = true;
                        // 淘汰严格旧于当前已推送 AU 的残缺槽位
                        for (auto& Slot : AuSlots)
                        {
                            if (Slot.Active && !NewerSequence(Slot.AuId, AuId))
                            {
                                Slot.Active = false;
                                DirectDropped.fetch_add(1, std::memory_order_relaxed);
                            }
                        }
                    };

                    // 立即发送首包 Ping + 关键帧请求以建立双向 UDP 路由并秒出首帧
                    RequestKeyframeNow();
                    while (!Stop.stop_requested() && !Stopping.load(std::memory_order_acquire))
                    {
                        const auto Now = Clock::now();
                        const double CurRttMs = DirectTransport->LastRttMs();
                        if (Now >= NextPing)
                        {
                            const auto NowUs = static_cast<std::uint64_t>(
                                std::chrono::duration_cast<std::chrono::microseconds>(Now.time_since_epoch())
                                    .count());
                            (void)DirectTransport->SendPing(NowUs);
                            const double FbSec = std::chrono::duration<double>(Now - LastFbTime).count();
                            if (FbSec >= 0.20)
                            {
                                const auto CurDrops = DirectDropped.load(std::memory_order_relaxed);
                                const auto CurBytes = DirectTransport->BytesReceived();
                                const auto DeltaDrops = CurDrops >= LastFbDrops ? CurDrops - LastFbDrops : 0ull;
                                const auto DeltaBytes = CurBytes >= LastFbBytes ? CurBytes - LastFbBytes : 0ull;
                                DirectLanTransport::FeedbackReport Fb{};
                                Fb.RttUs = CurRttMs > 0.0 ? static_cast<std::uint32_t>(CurRttMs * 1000.0) : 0u;
                                Fb.DeltaDropped = static_cast<std::uint32_t>(std::min<std::uint64_t>(DeltaDrops, 100000));
                                Fb.RxKbps = static_cast<std::uint32_t>((static_cast<double>(DeltaBytes) * 0.008) / FbSec);
                                (void)DirectTransport->SendFeedback(Fb);
                                LastFbDrops = CurDrops;
                                LastFbBytes = CurBytes;
                                LastFbTime = Now;
                            }
                            NextPing = Now + std::chrono::milliseconds(200);
                        }
                        // 静态桌面残缺尾帧超时检测：超过 max(18ms, 3*RTT) 仍未收齐分块立即驱逐并重请 IDR，彻底消除静屏永久冻结！
                        const auto SlotTimeoutMs = std::clamp<std::int64_t>(
                            CurRttMs > 0.0 ? static_cast<std::int64_t>(CurRttMs * 3.0 + 12.0) : 20, 18, 80);
                        for (auto& Slot : AuSlots)
                        {
                            if (Slot.Active &&
                                std::chrono::duration_cast<std::chrono::milliseconds>(Now - Slot.FirstSeen).count() >=
                                    SlotTimeoutMs)
                            {
                                Slot.Active = false;
                                GotKeyframe = false;
                                DirectDropped.fetch_add(1, std::memory_order_relaxed);
                                RequestKeyframeNow();
                            }
                        }
                        // RTT 自适应关键帧冷却（40~150ms，取代旧 400ms 死等），1% Low 帧恢复快 3~10 倍！
                        const auto KeyCooldownMs = std::clamp<std::int64_t>(
                            CurRttMs > 0.0 ? static_cast<std::int64_t>(CurRttMs * 3.0 + 25.0) : 60, 40, 150);
                        if (DirectForceKeyframe.load(std::memory_order_acquire) &&
                            (LastKeyframeReq == Clock::time_point{} ||
                                Now - LastKeyframeReq >= std::chrono::milliseconds(KeyCooldownMs)))
                        {
                            if (DirectTransport->SendKeyframeRequest())
                            {
                                DirectForceKeyframe.store(false, std::memory_order_release);
                                LastKeyframeReq = Now;
                            }
                        }
                        if (!DirectTransport->WaitReadableOrEvent(DirectSampleEvent, 12))
                            continue;
                        while (!Stop.stop_requested() && !Stopping.load(std::memory_order_acquire) &&
                            DirectTransport->PollVideoFrameInto(Chunk, 512))
                        {
                            const auto TotalRx = DirectTransport->BytesReceived();
                            const auto PrevRx = RtpBytes.exchange(TotalRx, std::memory_order_relaxed);
                            if (!PrevRx && TotalRx)
                                MarkFirst(RtpTick);
                            if (Chunk.Payload.size() <= DirectChunkHeaderSize)
                                continue;
                            const auto* Hdr = Chunk.Payload.data();
                            const std::uint32_t AuId = (std::uint32_t{Hdr[0]} << 24) |
                                (std::uint32_t{Hdr[1]} << 16) | (std::uint32_t{Hdr[2]} << 8) | Hdr[3];
                            const std::size_t ChunkIdx = Hdr[4];
                            const std::size_t ChunkCount = Hdr[5];
                            const bool IsKeyframe = Hdr[6] != 0;
                            if (ChunkCount == 0 || ChunkIdx >= ChunkCount)
                                continue;
                            if (HasPushedAu && !NewerSequence(AuId, LastPushedAuId))
                                continue;
                            if (ChunkCount == 1)
                            {
                                PushAu(AuId, Hdr + DirectChunkHeaderSize,
                                    Chunk.Payload.size() - DirectChunkHeaderSize, IsKeyframe);
                                continue;
                            }
                            AuSlot* Target = nullptr;
                            for (auto& Slot : AuSlots)
                            {
                                if (Slot.Active && Slot.AuId == AuId)
                                {
                                    Target = &Slot;
                                    break;
                                }
                            }
                            if (!Target)
                            {
                                for (auto& Slot : AuSlots)
                                {
                                    if (!Slot.Active)
                                    {
                                        Target = &Slot;
                                        break;
                                    }
                                }
                                if (!Target)
                                {
                                    Target = &AuSlots[0];
                                    for (auto& Slot : AuSlots)
                                    {
                                        if (NewerSequence(Target->AuId, Slot.AuId))
                                            Target = &Slot;
                                    }
                                    DirectDropped.fetch_add(1, std::memory_order_relaxed);
                                }
                                Target->Active = true;
                                Target->AuId = AuId;
                                Target->IsKeyframe = IsKeyframe;
                                Target->ExpectedChunks = ChunkCount;
                                Target->ReceivedChunks = 0;
                                Target->FirstSeen = Clock::now();
                                if (Target->Parts.size() < ChunkCount)
                                    Target->Parts.resize(ChunkCount);
                                Target->PartPresent.assign(ChunkCount, false);
                            }
                            if (ChunkIdx < Target->ExpectedChunks && !Target->PartPresent[ChunkIdx])
                            {
                                const std::size_t BodyLen = Chunk.Payload.size() - DirectChunkHeaderSize;
                                Target->Parts[ChunkIdx].assign(Hdr + DirectChunkHeaderSize,
                                    Hdr + DirectChunkHeaderSize + BodyLen);
                                Target->PartPresent[ChunkIdx] = true;
                                ++Target->ReceivedChunks;
                                if (Target->ReceivedChunks == Target->ExpectedChunks)
                                {
                                    std::size_t FullLen = 0;
                                    for (std::size_t I = 0; I < Target->ExpectedChunks; ++I)
                                        FullLen += Target->Parts[I].size();
                                    Merged.resize(FullLen);
                                    std::size_t Pos = 0;
                                    for (std::size_t I = 0; I < Target->ExpectedChunks; ++I)
                                    {
                                        std::memcpy(Merged.data() + Pos, Target->Parts[I].data(), Target->Parts[I].size());
                                        Pos += Target->Parts[I].size();
                                    }
                                    const auto ReadyAuId = Target->AuId;
                                    const bool ReadyKey = Target->IsKeyframe;
                                    Target->Active = false;
                                    PushAu(ReadyAuId, Merged.data(), Merged.size(), ReadyKey);
                                }
                            }
                        }
                        const auto DlStats = DirectTransport->ReadStats();
                        if (DlStats.VideoFramesDropped > LastTransportDrops)
                        {
                            DirectDropped.fetch_add(
                                DlStats.VideoFramesDropped - LastTransportDrops, std::memory_order_relaxed);
                            LastTransportDrops = DlStats.VideoFramesDropped;
                            RequestKeyframeNow();
                        }
                        if (const double Rtt = DirectTransport->LastRttMs(); Rtt >= 0.0)
                            NetworkStats->Rtt.store(Rtt, std::memory_order_relaxed);
                        NetworkStats->Lost.store(
                            static_cast<std::int64_t>(DlStats.VideoFramesDropped), std::memory_order_relaxed);
                        NetworkStats->Received.store(DlStats.PacketsReceived, std::memory_order_relaxed);
                    }
                });
        }
#endif

        void ConfigureSender()
        {
#ifdef _WIN32
            const bool Av1 = Options.Video.Codec == VideoCodec::Av1;
            const bool Hevc = Options.Video.Codec == VideoCodec::Hevc;
            const bool TrueColor = Options.Video.Chroma == VideoChroma::Yuv444;
            const bool Hdr = Options.Video.Color == VideoColor::Hdr10;
            const bool Nvenc = Av1 || Hevc || Options.NvencH264 || TrueColor;
            const bool Hardware = Nvenc || (!Options.Video.Software && HasFactory("mfh264enc"));
            const bool NativeSource = !Options.TestPattern && (Options.CaptureHdr || Options.NativeWgc);
            BitrateInBps = !Hardware;
            std::string Source;
            if (Options.TestPattern)
            {
                Source = "d3d11testsrc name=capture is-live=true pattern=ball ! "
                         "video/x-raw(memory:D3D11Memory),width=" +
                    std::to_string(Options.Video.MaxWidth) +
                    ",height=" + std::to_string(Options.Video.MaxHeight);
                if (Options.TestPatternFps)
                {
                    // Keep the synthetic source clock fixed when testing repeated frame-rate changes.
                    Source += ",framerate=" + std::to_string(Options.TestPatternFps) +
                        "/1 ! videorate drop-only=true";
                }
                else if (!CanChangeVideoFormat())
                {
                    Source += ",framerate=" + std::to_string(Options.Video.Fps) + "/1";
                }
                Backend = "Test pattern";
            }
            else if (NativeSource)
            {
                // 2 帧浅缓冲（1 帧编码中 + 1 帧最新待编），既防止 165Hz 相邻帧被 leaky 误杀，又杜绝多帧排队延迟。
                Source = "appsrc name=capture is-live=true do-timestamp=true format=time max-buffers=2 "
                         "max-bytes=0 leaky-type=downstream";
                Backend = Options.CaptureHdr ? (Hdr ? "WGC scRGB / HDR10" : "WGC scRGB / SDR tone mapping")
                                             : "WGC native";
            }
            else
            {
                // PC 主控端自带零延迟本机硬件指针，默认隐藏被控端画面中的重影光标；
                // 移动端触控板模式（SystemAssigned）或锁定游戏相对鼠标时按需开启被控光标。
                const bool ShowInitialCursor = Options.PeerPorts == LanPorts::SystemAssigned;
                Source = std::string("d3d11screencapturesrc name=capture show-cursor=") +
                    (ShowInitialCursor ? "true" : "false");
                if (Options.Monitor != 0)
                    Source += " monitor-handle=" + std::to_string(Options.Monitor);
                Source += " ! video/x-raw(memory:D3D11Memory),format=BGRA";
                if (!CanChangeVideoFormat())
                    Source += ",framerate=" + std::to_string(Options.Video.Fps) + "/1";
            }
            std::string Chain =
                Source + " ! d3d11convert gamma-mode=none primaries-mode=none ! capsfilter name=video_format";
            if (Options.NativeWgc)
                Chain += " caps-change-mode=delayed";
            Chain += " caps=\"" + RawVideoCaps(Options.Video) +
                "\" ! queue max-size-buffers=2 max-size-bytes=0 max-size-time=0 leaky=downstream ! ";
            const auto* Factory = Av1            ? "nvd3d11av1enc"
                : Hevc                           ? "nvd3d11h265enc"
                : (Options.NvencH264 || TrueColor) ? "nvd3d11h264enc"
                : Hardware                       ? "mfh264enc"
                                                 : "openh264enc";
            if (Nvenc)
            {
                const bool MobileLowLatency = Options.PeerPorts == LanPorts::SystemAssigned;
                // 高动态高码率弹性 VBV（2 帧缓冲上限 20000 kbits），完整支撑 4K/2.5K 150~500 Mbps 高熵画面零限速，
                // 同时保持 ultra-low-latency 零前瞻队列。
                const unsigned VbvKbits = MobileLowLatency
                    ? std::clamp((Options.Video.Kbps * 3u) / std::max(1u, std::min(Options.Video.Fps, 60u)), 1024u, 24000u)
                    : std::clamp((Options.Video.Kbps * 3u) / std::max(1u, Options.Video.Fps), 1500u, 24000u);
                // 极限低开销零延迟硬编：gop-size=600 消除 144Hz 下每 0.8s 一次的周期性大 IDR 卡顿
                // （断包/首帧/切屏均由按需 force_key_unit 瞬时补帧），将 100% 码率用于动态画面与清晰文字。
                Chain += std::string(Factory) +
                    " name=encoder preset=p1 tune=ultra-low-latency rc-mode=vbr multi-pass=disabled "
                    "spatial-aq=false temporal-aq=false strict-gop=true zerolatency=true gop-size=600" +
                    (Av1 ? "" : " repeat-sequence-header=true aud=false") +
                    " bitrate=" + std::to_string(Options.Video.Kbps) +
                    " max-bitrate=" + std::to_string(Options.Video.Kbps) +
                    " vbv-buffer-size=" + std::to_string(VbvKbits);
                const bool DirectVideo = Options.DirectLanKey.has_value();
                // DirectLan 模式直连 h265parse -> appsink（由 StartDirectSenderWorker 独立线程零拷贝拉取），
                // 砍掉多余的编码后 queue 线程跳点与 1~2 帧隐式排队；WebRTC 模式保留 2 帧紧凑非丢弃队列。
                if (!DirectVideo)
                    Chain += " ! queue max-size-buffers=2 max-size-bytes=0 max-size-time=0";
                if (DirectVideo)
                {
                    if (Av1)
                    {
                        Chain += " ! av1parse name=encoded ! video/x-av1,stream-format=obu-stream,alignment=tu";
                    }
                    else if (Hevc)
                    {
                        const auto* HevcProfile = TrueColor ? (Hdr ? "main-444-10" : "main-444")
                            : Hdr                           ? "main-10"
                                                            : "main";
                        Chain += std::string(" ! h265parse name=encoded config-interval=-1 ! "
                                             "video/x-h265,alignment=au,stream-format=byte-stream,profile=") +
                            HevcProfile;
                    }
                    else
                    {
                        Chain += std::string(" ! h264parse name=encoded config-interval=-1 ! "
                                             "video/x-h264,alignment=au,stream-format=byte-stream") +
                            (TrueColor ? ",profile=high-4:4:4" : "");
                    }
                    // drop=false 防止在 GOP 中间丢弃已编码 P 帧引发关键帧风暴；过载反压由上游 appsrc leaky 丢弃原始帧消化。
                    Chain += " ! appsink name=direct_sink sync=false async=false max-buffers=2 drop=false";
                }
                else if (Av1)
                {
                    Chain += " ! av1parse name=encoded ! video/x-av1,stream-format=obu-stream,alignment=tu ! "
                             "rtpav1pay name=pay pt=96 "
                             "! capsfilter "
                             "caps=\"application/x-rtp,media=video,encoding-name=AV1,payload=96,clock-rate=90000\"";
                }
                else if (Hevc)
                {
                    const auto* HevcProfile = TrueColor ? (Hdr ? "main-444-10" : "main-444")
                        : Hdr                           ? "main-10"
                                                        : "main";
                    Chain += std::string(" ! h265parse name=encoded config-interval=-1 ! "
                                         "video/x-h265,alignment=au,stream-format=byte-stream,profile=") +
                        HevcProfile +
                        " ! rtph265pay name=pay config-interval=-1 pt=96 mtu=1400 aggregate-mode=zero-latency "
                        "! capsfilter "
                        "caps=\"application/x-rtp,media=video,encoding-name=H265,payload=96,clock-rate=90000\"";
                }
                else if (TrueColor)
                {
                    Chain += " ! h264parse name=encoded config-interval=-1 ! "
                             "video/x-h264,alignment=au,profile=high-4:4:4 "
                             "! rtph264pay name=pay config-interval=-1 pt=96 mtu=1400 aggregate-mode=zero-latency "
                             "! capsfilter "
                             "caps=\"application/x-rtp,media=video,encoding-name=H264,payload=96,clock-rate=90000\"";
                }
                else
                {
                    Chain += H264RtpOutput;
                }
            }
            else
            {
                if (Hardware)
                    Chain += "mfh264enc name=encoder bitrate=" + std::to_string(Options.Video.Kbps);
                else
                    Chain += "d3d11download ! videoconvert ! video/x-raw,format=I420 ! openh264enc "
                             "name=encoder complexity=low "
                             "rate-control=bitrate enable-frame-skip=true bitrate=" +
                        std::to_string(Options.Video.Kbps * 1000u);
                if (Options.DirectLanKey.has_value())
                    Chain += " ! h264parse name=encoded config-interval=-1 ! "
                             "video/x-h264,alignment=au,stream-format=byte-stream ! "
                             "appsink name=direct_sink sync=false async=false max-buffers=2 drop=false";
                else
                    Chain += H264RtpOutput;
            }
#else
            const bool Hardware = false;
            const auto* Factory = "openh264enc";
            BitrateInBps = true;
            Backend = "Test pattern";
            std::string Chain =
                "videotestsrc name=capture is-live=true pattern=ball ! video/x-raw,format=I420" +
                SizeCaps(Options.Video) +
                " ! queue max-size-buffers=2 max-size-bytes=0 max-size-time=0 leaky=downstream "
                "! openh264enc name=encoder complexity=low rate-control=bitrate enable-frame-skip=true "
                "bitrate=" +
                std::to_string(Options.Video.Kbps * 1000u) + H264RtpOutput;
#endif
            Video = ParseBin(Chain);
            gst_bin_add(GST_BIN(Pipeline), Video);
            auto Encoder = Object(gst_bin_get_by_name(GST_BIN(Video), "encoder"));
            const auto* Cls = G_OBJECT_GET_CLASS(Encoder.get());
            if (g_object_class_find_property(const_cast<GObjectClass*>(Cls), "low-latency"))
                g_object_set(Encoder.get(), "low-latency", TRUE, nullptr);
            if (g_object_class_find_property(const_cast<GObjectClass*>(Cls), "bframes"))
                g_object_set(Encoder.get(), "bframes", 0u, nullptr);
            if (g_object_class_find_property(const_cast<GObjectClass*>(Cls), "repeat-sequence-header"))
                g_object_set(Encoder.get(), "repeat-sequence-header",
                    Options.Video.Codec == VideoCodec::H264 ? FALSE : TRUE, nullptr);
#ifdef _WIN32
            if (Nvenc && g_object_class_find_property(const_cast<GObjectClass*>(Cls), "gop-size"))
                // 无线与局域网远控统一采用无限 GOP（依赖 RTCP PLI 按需恢复关键帧），避免周期性 IDR 突发尖峰拉低 1% Low 帧。
                g_object_set(Encoder.get(), "gop-size", -1, nullptr);
            else if (Hardware && g_object_class_find_property(const_cast<GObjectClass*>(Cls), "gop-size"))
                g_object_set(Encoder.get(), "gop-size", static_cast<gint>(Options.Video.Fps), nullptr);
#else
            if (Hardware && g_object_class_find_property(const_cast<GObjectClass*>(Cls), "gop-size"))
                g_object_set(Encoder.get(), "gop-size", static_cast<gint>(Options.Video.Fps), nullptr);
#endif
            if (!Hardware)
                g_object_set(Encoder.get(), "gop-size", Options.Video.Fps, nullptr);
            auto Capture = Object(gst_bin_get_by_name(GST_BIN(Video), "capture"));
#ifdef _WIN32
            if (Capture && !Options.TestPattern && !NativeSource)
            {
                DesktopSource = Capture.get(); // Owned by the video bin.
                HasCaptureApi =
                    g_object_class_find_property(G_OBJECT_GET_CLASS(DesktopSource), "capture-api") != nullptr;
                if (HasCaptureApi)
                {
                    // DXGI is the element default, with WGC fallback for unsupported outputs.
                    if (Options.UseWgc)
                        gst_util_set_object_arg(G_OBJECT(DesktopSource), "capture-api", "wgc");
                    g_object_set(DesktopSource, "show-border", FALSE, nullptr);
                }
            }
            if (NativeSource)
            {
                gint64 Luid = 0;
                const auto Found =
                    g_object_class_find_property(G_OBJECT_GET_CLASS(Encoder.get()), "adapter-luid");
                if (Found)
                    g_object_get(Encoder.get(), "adapter-luid", &Luid, nullptr);
                NativeCapture = std::make_unique<WgcCapture>(Capture.get(), Pipeline, Options.Monitor,
                    Found && Luid ? std::optional<std::int64_t>(Luid) : std::nullopt, Options.Video,
                    Options.CaptureHdr ? std::optional(Options.SdrWhiteNits) : std::nullopt);
                if (!Options.CaptureHdr)
                {
                    Backend = NativeCapture->UsesDxgiDirtyRects() ? "DXGI DirtyRect" : "WGC native";
                }
            }
#endif
            if (Options.PeerPorts == LanPorts::SystemAssigned)
            {
                if (auto Pay = Object(gst_bin_get_by_name(GST_BIN(Video), "pay")))
                {
                    if (auto PlayoutDelay = Object(CreatePlayoutDelayExtension()))
                    {
                        gst_rtp_header_extension_set_id(PlayoutDelay.get(), 5);
                        g_signal_emit_by_name(Pay.get(), "add-extension", PlayoutDelay.get());
                    }
                }
            }
            if (Options.Video.NetworkKbps && !Options.DirectLanKey.has_value())
                ConfigureCongestionControl();
            if (!Backend.empty())
                Backend += " / ";
            Backend += LongName(Factory);
#ifdef _WIN32
            if (Options.DirectLanKey.has_value())
            {
                const char* CodecTag = Av1 ? "AV1" : Hevc ? "H.265" : "H.264";
                Backend = std::string(Nvenc ? "DirectLan USO+FEC / NVENC " : "DirectLan USO+FEC / ") + CodecTag;
                DirectTransport = std::make_unique<DirectLanTransport>(
                    Options.Local, 0, *Options.DirectLanKey, true);
                DirectAppElement = gst_bin_get_by_name(GST_BIN(Video), "direct_sink");
            }
#endif
            MediaElement = Encoder.release();
            Encoded = gst_bin_get_by_name(GST_BIN(Video), "encoded");
            if (Capture)
                WatchCapture(Capture.get());
            WatchCodec(MediaElement, "sink");
            Watch(Encoded, "src", false);
            if (!Options.DirectLanKey.has_value())
            {
                Watch(Video, "src", true);
                LinkSender(Video, RequestPad);
            }
        }

#ifndef _WIN32
        void SetLinuxReceiveCaps(const GstSDPMedia* Offer)
        {
            auto Caps = decltype(LastCaps)(
                gst_caps_from_string(
                    "application/x-rtp,media=video,encoding-name=H264,payload=96,clock-rate=90000"),
                gst_caps_unref);
            // webrtcbin requires local codec preferences to include the offered transport feedback extension.
            const auto Mapping = std::string("3 ") + TwccUri;
            for (guint I = 0; I < gst_sdp_media_attributes_len(Offer); ++I)
            {
                const auto* Attribute = gst_sdp_media_get_attribute(Offer, I);
                if (g_str_equal(Attribute->key, "extmap") && Attribute->value && Mapping == Attribute->value)
                {
                    gst_caps_set_simple(Caps.get(), "extmap-3", G_TYPE_STRING, TwccUri, nullptr);
                    break;
                }
            }
            if (ReceiveTransceiver)
            {
                g_object_set(ReceiveTransceiver.get(), "codec-preferences", Caps.get(), nullptr);
            }
            else
            {
                GstWebRTCRTPTransceiver* Raw = nullptr;
                g_signal_emit_by_name(Rtc, "add-transceiver", GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_RECVONLY,
                    Caps.get(), &Raw);
                if (!Raw)
                    throw std::runtime_error("cannot create H.264 receive transceiver");
                ReceiveTransceiver.reset(Raw);
            }
        }

        void ConfigureLinuxVideo()
        {
            auto* Render = static_cast<GstElement*>(Options.VideoWindow);
            // OpenH264 needs Annex B even when a hardware decoder also advertises AVC input.
            std::string Chain =
                "rtph264depay name=depay wait-for-keyframe=true request-keyframe=true ! h264parse "
                "! video/x-h264,stream-format=byte-stream,alignment=au";
            if (Options.ExactVideo)
                Chain += ",width=" + std::to_string(Options.Video.MaxWidth) +
                    ",height=" + std::to_string(Options.Video.MaxHeight);
            Chain +=
                " ! decodebin name=decoder caps=\"video/x-raw(ANY)\" expose-all-streams=false ! "
                "queue name=decoded max-size-buffers=2 max-size-bytes=0 max-size-time=0 leaky=downstream ! ";
            Chain += Render ? "videoconvert name=output" : "fakesink name=render sync=false async=false";
            auto Branch = Object(GST_ELEMENT(gst_object_ref_sink(ParseBin(Chain, FALSE))));
            if (!gst_bin_add(GST_BIN(Pipeline), Branch.get()))
                throw std::runtime_error("cannot add video receive bin");
            Video = Branch.get();

            // The queue also has an unlinked sink until decodebin exposes raw video. Ghost only the RTP input.
            auto Depay = Object(gst_bin_get_by_name(GST_BIN(Video), "depay"));
            auto RtpInput = Object(gst_element_get_static_pad(Depay.get(), "sink"));
            auto Input = Object(GST_PAD(gst_object_ref_sink(gst_ghost_pad_new("sink", RtpInput.get()))));
            if (!gst_element_add_pad(Video, Input.get()))
                throw std::runtime_error("cannot expose the H.264 RTP input");

            auto Decoder = Object(gst_bin_get_by_name(GST_BIN(Video), "decoder"));
            if (Options.Video.Software)
                g_object_set(Decoder.get(), "force-sw-decoders", TRUE, nullptr);
            else
                g_signal_connect(Decoder.get(), "autoplug-sort", G_CALLBACK(PreferHardware), nullptr);
            MediaElement = gst_bin_get_by_name(GST_BIN(Video), "decoded");
            Watch(Video, "sink", true);
            WatchFirst(MediaElement, "sink", DecodeTick);
            if (Render)
            {
                if (!GST_IS_ELEMENT(Render))
                    throw std::runtime_error("Linux videoWindow must be a GStreamer element");
                // Keep GTK's creation reference even if it is still floating. The bin acquires its own.
                if (g_object_is_floating(Render))
                    gst_object_ref_sink(Render);
                if (!gst_bin_add(GST_BIN(Video), Render))
                    throw std::runtime_error("cannot add the GTK video sink");
                auto Output = Object(gst_bin_get_by_name(GST_BIN(Video), "output"));
                if (!gst_element_link(Output.get(), Render))
                    throw std::runtime_error("cannot link the GTK video sink");
                // GTK can reuse its sink after disconnect. Keep the session probe on our side of the link.
                Watch(Output.get(), "src", false);
            }
            else
            {
                Sink = gst_bin_get_by_name(GST_BIN(Video), "render");
                Watch(Sink, "sink", false);
            }
        }
#endif

        void ConfigureReceiver()
        {
#ifdef _WIN32
            const bool Av1 = Options.Video.Codec == VideoCodec::Av1;
            const bool Hevc = Options.Video.Codec == VideoCodec::Hevc;
            const bool TrueColor = Options.Video.Chroma == VideoChroma::Yuv444;
            const bool Hdr = Options.Video.Color == VideoColor::Hdr10;
            const auto* Factory = Av1 ? "d3d11av1dec"
                : Hevc                ? (TrueColor ? (HasFactory("nvh265dec") ? "nvh265dec" : "avdec_h265")
                                                   : (HasFactory("d3d11h265dec") ? "d3d11h265dec"
                                                         : HasFactory("nvh265dec") ? "nvh265dec"
                                                                                   : "avdec_h265"))
                : TrueColor           ? (HasFactory("nvh264dec") ? "nvh264dec" : "avdec_h264")
                : !Options.Video.Software && HasFactory("d3d11h264dec") ? "d3d11h264dec"
                                                                        : "openh264dec";
            const bool DirectVideo = Options.DirectLanKey.has_value() && Options.DirectLanPeer.has_value();
            std::string Chain;
            if (DirectVideo)
            {
                const char* SrcCaps = Av1
                    ? "video/x-av1,stream-format=obu-stream,alignment=tu"
                    : Hevc
                    ? "video/x-h265,stream-format=byte-stream,alignment=au"
                    : "video/x-h264,stream-format=byte-stream,alignment=au";
                Chain = std::string("appsrc name=direct_src is-live=true do-timestamp=true emit-signals=false format=time "
                                    "max-buffers=2 max-bytes=0 stream-type=stream caps=\"") +
                    SrcCaps + "\" ! " + (Av1 ? "av1parse ! " : Hevc ? "h265parse ! " : "h264parse ! ");
            }
            else
            {
                Chain = Av1
                    ? "rtpav1depay wait-for-keyframe=true request-keyframe=true ! av1parse ! "
                    : Hevc
                    ? "rtph265depay wait-for-keyframe=true request-keyframe=true ! h265parse ! "
                    : "rtph264depay wait-for-keyframe=true request-keyframe=true ! h264parse ! ";
            }
            if (Av1 || Hevc || Options.ExactVideo)
            {
                ReceiveWidthLimit = Options.Video.MaxWidth;
                ReceiveHeightLimit = Options.Video.MaxHeight;
                Chain += std::string("capsfilter name=receive_format caps=\"") +
                    (Av1 ? "video/x-av1" : Hevc ? "video/x-h265" : "video/x-h264") +
                    ",width=" + std::to_string(ReceiveWidthLimit) +
                    ",height=" + std::to_string(ReceiveHeightLimit) + "\" ! ";
            }
            const bool IsD3d11HwDec = std::string_view(Factory).starts_with("d3d11");
            const bool IsNvHwDec = std::string_view(Factory).starts_with("nv");
            Chain += std::string(Factory) + " name=decoder qos=false";
            if (IsD3d11HwDec || IsNvHwDec)
                Chain += " automatic-request-sync-points=true";
            if (IsNvHwDec)
                Chain += " max-display-delay=0";
            Chain += " ! ";
            if (TrueColor && IsNvHwDec)
            {
                // NVDEC 硬件解码 Y444/Y444_16LE 直送 d3d11videosink。
                Chain += std::string("video/x-raw(ANY),format=") +
                    (Hevc && Hdr ? "Y444_16LE" : "Y444") + " ! ";
            }
            else if (Hdr)
            {
                Chain += "video/x-raw(memory:D3D11Memory),format=P010_10LE,colorimetry=bt2100-pq ! ";
            }
            Chain += "queue max-size-buffers=1 max-size-bytes=0 max-size-time=0 leaky=downstream ! ";
            if (Options.VideoWindow)
            {
                // 关闭 qos 并将 processing-deadline 与 throttle-time 压至 0，消除 GstBaseSink 默认 20ms 隐式处理余量。
                Chain += "d3d11videosink name=render sync=false async=false qos=false "
                         "processing-deadline=0 max-lateness=-1 throttle-time=0 force-aspect-ratio=true "
                         "enable-navigation-events=false";
                if (Hdr)
                    Chain += Options.HdrOutput
                        ? " display-format=r10g10b10a2-unorm"
                        : " display-format=b8g8r8a8-unorm gamma-mode=remap primaries-mode=fast";
            }
            else
            {
                Chain += "fakesink name=render sync=false async=false qos=false processing-deadline=0";
            }
            Video = ParseBin(Chain);
            gst_bin_add(GST_BIN(Pipeline), Video);
            MediaElement = gst_bin_get_by_name(GST_BIN(Video), "decoder");
            Sink = gst_bin_get_by_name(GST_BIN(Video), "render");
            if (Options.VideoWindow)
            {
                gst_video_overlay_set_window_handle(GST_VIDEO_OVERLAY(Sink),
                    reinterpret_cast<guintptr>(Options.VideoWindow));
                gst_video_overlay_handle_events(GST_VIDEO_OVERLAY(Sink), FALSE);
            }
            if (!DirectVideo)
            {
                Watch(Video, "sink", true);
            }
            else
            {
                DirectTransport = std::make_unique<DirectLanTransport>(
                    Options.Local, 0, *Options.DirectLanKey, false);
                DirectTransport->SetPeer(*Options.DirectLanPeer);
                DirectAppElement = gst_bin_get_by_name(GST_BIN(Video), "direct_src");
                if (auto SrcPad = Object(gst_element_get_static_pad(DirectAppElement, "src")))
                {
                    gst_pad_add_probe(
                        SrcPad.get(), GST_PAD_PROBE_TYPE_EVENT_UPSTREAM,
                        +[](GstPad*, GstPadProbeInfo* Info, gpointer Data)
                        {
                            auto* Event = GST_PAD_PROBE_INFO_EVENT(Info);
                            if (Event && gst_video_event_is_force_key_unit(Event))
                            {
                                auto& Self = *static_cast<EndpointState*>(Data);
                                Self.DirectForceKeyframe.store(true, std::memory_order_release);
                                if (Self.DirectSampleEvent)
                                    SetEvent(Self.DirectSampleEvent);
                            }
                            return GST_PAD_PROBE_OK;
                        },
                        this, nullptr);
                }
            }
            WatchCodec(MediaElement, "src");
            Watch(Sink, "sink", false);
            if (auto DecSink = Object(gst_element_get_static_pad(MediaElement, "sink")))
            {
                gst_pad_add_probe(
                    DecSink.get(), GST_PAD_PROBE_TYPE_BUFFER,
                    +[](GstPad*, GstPadProbeInfo* Info, gpointer Data)
                    {
                        auto& Self = *static_cast<EndpointState*>(Data);
                        Self.ObserveEncodedBuffer(GST_PAD_PROBE_INFO_BUFFER(Info));
                        return GST_PAD_PROBE_OK;
                    },
                    this, nullptr);
            }
            Backend = LongName(Factory);
            if (DirectVideo)
            {
                const char* CodecTag = Av1 ? "AV1" : Hevc ? "H.265" : "H.264";
                Backend = std::string("DirectLan URO+FEC / D3D11 ") + CodecTag;
            }
#else
            ConfigureLinuxVideo();
#endif
            g_signal_connect(Rtc, "pad-added",
                G_CALLBACK(+[](GstElement*, GstPad* Pad, gpointer Data)
                    {
                        auto& Self = *static_cast<EndpointState*>(Data);
                        if (GST_PAD_DIRECTION(Pad) != GST_PAD_SRC)
                            return;
                        GstWebRTCRTPTransceiver* Raw = nullptr;
                        g_object_get(Pad, "transceiver", &Raw, nullptr);
                        auto Transceiver = Gobject(Raw);
                        auto Kind = GST_WEBRTC_KIND_UNKNOWN;
                        if (Transceiver)
                            g_object_get(Transceiver.get(), "kind", &Kind, nullptr);
                        auto* Branch = Kind == GST_WEBRTC_KIND_VIDEO ? Self.Video
                            : Kind == GST_WEBRTC_KIND_AUDIO          ? Self.Audio
                                                                     : nullptr;
                        auto Input = Object(Branch ? gst_element_get_static_pad(Branch, "sink") : nullptr);
                        if (!Input || gst_pad_link(Pad, Input.get()) != GST_PAD_LINK_OK)
                            Self.LinkError = true;
                    }),
                this);
        }

#ifdef _WIN32
        void ConfigureAudio()
        {
            constexpr char Queue[] =
                "queue max-size-buffers=0 max-size-bytes=0 max-size-time=120000000 leaky=downstream";
            if (Options.Sending)
            {
                Audio = ParseBin(
                    std::string("wasapi2src loopback=true low-latency=true continue-on-error=true ! ") +
                    Queue +
                    " ! audioconvert ! audioresample ! audio/x-raw,format=S16LE,rate=48000,channels=2 "
                    "! opusenc bitrate=96000 ! rtpopuspay pt=111 "
                    "! capsfilter "
                    "caps=\"application/"
                    "x-rtp,media=audio,encoding-name=OPUS,clock-rate=48000,encoding-params=(string)2,payload="
                    "111\"");
                gst_bin_add(GST_BIN(Pipeline), Audio);
                LinkSender(Audio, AudioRequestPad);
                return;
            }
            Audio = ParseBin(std::string("rtpopusdepay ! opusdec name=audio_decoder ! ") + Queue +
                " ! audioconvert ! audioresample ! wasapi2sink name=audio_output low-latency=true "
                "continue-on-error=true async=false");
            gst_bin_add(GST_BIN(Pipeline), Audio);
            AudioOutput = gst_bin_get_by_name(GST_BIN(Audio), "audio_output");
            g_object_set(AudioOutput, "mute", Options.AudioMuted, nullptr);
            auto Decoder = Object(gst_bin_get_by_name(GST_BIN(Audio), "audio_decoder"));
            auto Output = Object(gst_element_get_static_pad(Decoder.get(), "src"));
            gst_pad_add_probe(
                Output.get(), GST_PAD_PROBE_TYPE_BUFFER,
                +[](GstPad*, GstPadProbeInfo*, gpointer Data)
                {
                    static_cast<EndpointState*>(Data)->AudioBuffers.fetch_add(1, std::memory_order_relaxed);
                    return GST_PAD_PROBE_OK;
                },
                this, nullptr);
        }
#endif

        void ConfigureIce()
        {
            GstWebRTCICE* Raw = nullptr;
            g_object_get(Rtc, "ice-agent", &Raw, nullptr);
            auto Ice = Object(Raw);
            if (!Ice || !g_object_class_find_property(G_OBJECT_GET_CLASS(Ice.get()), "ice-tcp"))
            {
                throw std::runtime_error("GStreamer libnice ICE agent is unavailable");
            }
            g_object_set(Ice.get(), "ice-tcp", FALSE, "ice-udp", TRUE, "min-rtp-port",
                static_cast<guint>(FirstMediaPort), "max-rtp-port", static_cast<guint>(LastMediaPort),
                nullptr);
            gboolean Accepted = FALSE;
            g_signal_emit_by_name(Ice.get(), "add-local-ip-address", Options.Local.Str().c_str(), &Accepted);
            if (!Accepted)
                throw std::runtime_error("ICE could not bind the authenticated local interface");
            if (!Options.Ice.StunUri.empty())
                g_object_set(Rtc, "stun-server", Options.Ice.StunUri.c_str(), nullptr);
            if (!Options.Ice.TurnUri.empty())
            {
                g_object_set(Rtc, "ice-transport-policy", GST_WEBRTC_ICE_TRANSPORT_POLICY_RELAY,
                    "turn-server", Options.Ice.TurnUri.c_str(), nullptr);
            }
        }

        void ConfigureCongestionControl()
        {
            if (!HasFactory("rtpgccbwe"))
                throw std::runtime_error("WebRTC congestion control plugin is unavailable");
            auto Header = Object(gst_rtp_header_extension_create_from_uri(TwccUri));
            if (!Header)
                throw std::runtime_error("WebRTC transport feedback is unavailable");
            gst_rtp_header_extension_set_id(Header.get(), 3);
            auto Pay = Object(gst_bin_get_by_name(GST_BIN(Video), "pay"));
            g_signal_emit_by_name(Pay.get(), "add-extension", Header.get());
            g_signal_connect(Rtc, "request-aux-sender",
                G_CALLBACK(+[](GstElement*, GstWebRTCDTLSTransport*, gpointer Data) -> GstElement*
                    {
                        auto& State = *static_cast<EndpointState*>(Data);
                        auto Estimator = gst_element_factory_make("rtpgccbwe", nullptr);
                        if (!Estimator)
                            return nullptr;
                        g_object_set(Estimator, "min-bitrate", 500000u, "max-bitrate",
                            State.Options.Video.NetworkKbps * 1000u, "estimated-bitrate",
                            State.Options.Video.Kbps * 1250u, nullptr);
                        g_signal_connect(Estimator, "notify::estimated-bitrate",
                            G_CALLBACK(+[](GObject* Object, GParamSpec*, gpointer Userdata)
                                {
                                    guint Estimate = 0;
                                    g_object_get(Object, "estimated-bitrate", &Estimate, nullptr);
                                    static_cast<EndpointState*>(Userdata)->AvailableBps = Estimate;
                                }),
                            &State);
                        return Estimator;
                    }),
                this);
        }

        void SetBitrate(unsigned Next)
        {
            std::scoped_lock Lock(BitrateMutex);
            const unsigned Current = TargetKbps.load(std::memory_order_relaxed);
            if (!Next || Next == Current || !MediaElement)
                return;
            const guint Scaled = static_cast<guint>(Next * (BitrateInBps ? 1000u : 1u));
            const bool HasMaxBitrate =
                g_object_class_find_property(G_OBJECT_GET_CLASS(MediaElement), "max-bitrate") != nullptr;
            // 升码率时先升 max-bitrate 再升 bitrate，降码率时先降 bitrate 再降 max-bitrate，
            // 且不再动态改写 vbv-buffer-size，彻底杜绝 NvEncReconfigureEncoder 参数错序触发 40~150ms 会话重建！
            if (HasMaxBitrate)
            {
                if (Next >= Current)
                {
                    g_object_set(MediaElement, "max-bitrate", Scaled, "bitrate", Scaled, nullptr);
                }
                else
                {
                    g_object_set(MediaElement, "bitrate", Scaled, "max-bitrate", Scaled, nullptr);
                }
            }
            else
            {
                g_object_set(MediaElement, "bitrate", Scaled, nullptr);
            }
            TargetKbps.store(Next, std::memory_order_release);
        }

        void SampleNetwork()
        {
            const auto Now = Clock::now();
            if (Now < NextStats)
                return;
            NextStats = Now + std::chrono::seconds(1);
#ifdef _WIN32
            if (DirectTransport)
                return;
#endif
            QueryNetworkStats(Rtc, NetworkStats);
            const auto RawLost = NetworkStats->Lost.load(std::memory_order_relaxed);
            const auto CurLost = RawLost > 0 ? static_cast<std::uint64_t>(RawLost) : 0ull;
            const auto DeltaLost = CurLost >= LastSampledLost ? CurLost - LastSampledLost : 0ull;
            LastSampledLost = CurLost;
            if (!Options.Sending || !Options.Video.NetworkKbps)
                return;
            const auto Limit = Options.Video.JitterMs <= 25
                ? std::min(Options.Video.Kbps, Options.EncoderLimitKbps)
                : Options.EncoderLimitKbps;
            // 局域网当前统计窗口零丢包时，VBR 空闲桌面码率低于上限不代表拥塞，保持用户目标码率上限。
            if (Options.Ice.Route == MediaRoute::Lan && DeltaLost == 0)
            {
                SetBitrate(Limit);
                return;
            }
            SetBitrate(AdaptiveTargetKbps(TargetKbps.load(std::memory_order_relaxed), AvailableBps, Limit));
        }

        void ApplyInput(Input Event)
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

        void ReceiveInput(GBytes* Message, bool Motion)
        {
            if (!Message || Stopping || !Options.Input)
                return;
            gsize Size = 0;
            auto* Raw = static_cast<const std::uint8_t*>(g_bytes_get_data(Message, &Size));
            const std::span<const std::uint8_t> Packet(Raw, Size);
            std::scoped_lock Lock(InputMutex);
            if (InputClosed || Stopping)
                return;
            if (Motion)
            {
                if (Size != InputSize + 8)
                    return;
                const auto Event = DecodeInput(Packet.first<InputSize>());
                const auto Epoch = ReadSequence(Packet.subspan<InputSize, 4>());
                const auto Sequence = ReadSequence(Packet.last<4>());
                if (!Event || Event->Kind != InputKind::Move || !NewerSequence(Sequence, MotionSequence) ||
                    NewerSequence(InputEpoch, Epoch))
                    return;
                MotionSequence = Sequence;
                if (Epoch == InputEpoch)
                    ApplyInput(*Event);
                else
                    PendingMotion = QueuedMotion{Epoch, *Event};
                return;
            }
            if (Size != InputSize && Size != 2 * InputSize)
                return;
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
                        ValidPrefix = false;
                    else
                        ApplyInput(*Position);
                }
                if (ValidPrefix)
                    ApplyInput(*Event);
            }
            // A drag move can arrive before its button-down. Keep only the newest position
            // until that edge arrives, and never apply a pre-release move after button-up.
            if (PendingMotion && !NewerSequence(PendingMotion->Epoch, InputEpoch))
            {
                if (PendingMotion->Epoch == InputEpoch)
                    ApplyInput(PendingMotion->Event);
                PendingMotion.reset();
            }
        }

        void PrepareChannel(GstWebRTCDataChannel* Candidate, bool Local)
        {
            if (Local != Options.Sending)
                return;
            gchar* Label = nullptr;
            gboolean Ordered = FALSE;
            gint Retries = 0, Lifetime = 0;
            g_object_get(Candidate, "label", &Label, "ordered", &Ordered, "max-retransmits", &Retries,
                "max-packet-lifetime", &Lifetime, nullptr);
            const auto Name = OwnedString(Label);
            const bool Motion = Name == MotionLabel && !Ordered && Retries == 0 && Lifetime == -1;
            if (!Motion && (Name != ChannelLabel || !Ordered || Retries != -1 || Lifetime != -1))
                return;
            std::scoped_lock Lock(Mutex);
            auto& Target = Motion ? MotionChannel : Channel;
            if (Target || Stopping)
                return;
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
                    g_signal_connect(Candidate, "on-close",
                        G_CALLBACK(+[](GstWebRTCDataChannel*, gpointer Data)
                            { static_cast<EndpointState*>(Data)->InputChannelClosed.release(); }),
                        this);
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
                        std::scoped_lock Lock(Self.InputMutex);
                        Self.InputClosed = true;
                        if (Self.Options.Release)
                            Self.Options.Release();
                    }),
                this);
        }

        ~EndpointState()
        {
            Stopping = true;
#ifdef _WIN32
            if (DirectAppElement)
            {
                if (Options.Sending)
                    gst_app_sink_set_drop(GST_APP_SINK(DirectAppElement), TRUE);
                else
                    gst_app_src_end_of_stream(GST_APP_SRC(DirectAppElement));
            }
            if (DirectSampleEvent)
                SetEvent(DirectSampleEvent);
            if (DirectWorker.joinable())
            {
                DirectWorker.request_stop();
                DirectWorker.join();
            }
            if (NativeCapture)
                NativeCapture->Stop();
#endif
            GstWebRTCDataChannel* ClosingChannel = nullptr;
            GstWebRTCDataChannel* ClosingMotion = nullptr;
            {
                std::scoped_lock Guard(Mutex);
                ChannelIsOpen.store(false, std::memory_order_release);
                MotionIsOpen.store(false, std::memory_order_release);
                ClosingChannel = std::exchange(Channel, nullptr);
                ClosingMotion = std::exchange(MotionChannel, nullptr);
            }
            if (ClosingMotion)
                gst_webrtc_data_channel_close(ClosingMotion);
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
                        InputChannelClosed.try_acquire_for(std::chrono::milliseconds(250));
                }
#endif
            }
            if (Pipeline)
                gst_element_set_state(Pipeline, GST_STATE_NULL);
#ifdef _WIN32
            if (DirectAppElement && Options.Sending)
            {
                GstAppSinkCallbacks EmptyCallbacks{};
                gst_app_sink_set_callbacks(GST_APP_SINK(DirectAppElement), &EmptyCallbacks, nullptr, nullptr);
            }
            if (DirectSampleEvent)
            {
                CloseHandle(DirectSampleEvent);
                DirectSampleEvent = nullptr;
            }
            StopRecordingInternal();
            {
                std::scoped_lock Lock(RecordMutex);
                if (LastKeyframeBuf)
                {
                    gst_buffer_unref(LastKeyframeBuf);
                    LastKeyframeBuf = nullptr;
                }
            }
            NativeCapture.reset();
#else
            auto* Render = static_cast<GstElement*>(Options.VideoWindow);
            if (!Options.Sending && Video && GST_IS_ELEMENT(Render) &&
                gst_object_has_as_parent(GST_OBJECT(Render), GST_OBJECT(Video)))
            {
                gst_bin_remove(GST_BIN(Video), Render);
            }
#endif
            for (auto* Closing : {ClosingChannel, ClosingMotion})
            {
                if (!Closing)
                    continue;
                g_signal_handlers_disconnect_by_data(Closing, this);
                g_signal_handlers_disconnect_by_data(Closing, &ChannelIsOpen);
                g_signal_handlers_disconnect_by_data(Closing, &MotionIsOpen);
                g_object_unref(Closing);
            }
            for (auto* Pad : {RequestPad, AudioRequestPad})
            {
                if (!Pad)
                    continue;
                gst_element_release_request_pad(Rtc, Pad);
                gst_object_unref(Pad);
            }
            if (AudioOutput)
                gst_object_unref(AudioOutput);
            if (Sink)
                gst_object_unref(Sink);
#ifdef _WIN32
            if (DirectAppElement)
                gst_object_unref(DirectAppElement);
            DirectTransport.reset();
#endif
            if (Encoded)
                gst_object_unref(Encoded);
            if (MediaElement)
                gst_object_unref(MediaElement);
            if (Pipeline)
                gst_object_unref(Pipeline);
        }
    };

    Endpoint::Endpoint(Options Options) : State(std::make_unique<EndpointState>(std::move(Options)))
    {
    }

    Endpoint::~Endpoint() = default;

    void Endpoint::Start()
    {
        Initialize({});
        auto& S = *State;
#ifdef _WIN32
        if (S.Options.Video.Codec == VideoCodec::Av1 &&
            !SupportsAv1Video(S.Options.Sending, S.Options.Video.MaxWidth, S.Options.Video.MaxHeight))
        {
            throw std::runtime_error("the AV1 hardware backend is unavailable");
        }
        if (S.Options.Video.Codec == VideoCodec::Hevc &&
            !SupportsHevcVideo(S.Options.Sending, S.Options.Video.MaxWidth, S.Options.Video.MaxHeight,
                S.Options.Video.Chroma == VideoChroma::Yuv444))
        {
            throw std::runtime_error("the HEVC hardware backend is unavailable");
        }
#else
        if (S.Options.Sending && !S.Options.TestPattern)
            throw std::runtime_error("Linux sending requires a test pattern");
        if (S.Options.Ice.Route != MediaRoute::Lan || S.Options.Video.Codec != VideoCodec::H264 ||
            S.Options.Video.Color == VideoColor::Hdr10 || S.Options.Audio)
        {
            throw std::runtime_error("the Linux endpoint supports LAN SDR H.264 video with a DataChannel");
        }
#endif
        for (auto Name : {"webrtcbin", "nicesrc", "nicesink", "rtpbin", "sctpenc", "sctpdec", "dtlssrtpenc",
                 "dtlssrtpdec", "appsrc", "appsink"})
        {
            if (!HasFactory(Name))
                throw std::runtime_error(std::string("required GStreamer element missing: ") + Name);
        }
        S.Pipeline = gst_pipeline_new(nullptr);
        if (!S.Pipeline)
            throw std::runtime_error("cannot create media pipeline");
        S.Rtc = gst_element_factory_make("webrtcbin", "rtc");
        if (!S.Rtc)
            throw std::runtime_error("cannot create webrtcbin");
        gst_bin_add(GST_BIN(S.Pipeline), S.Rtc);
        const guint EffectiveLatencyMs = S.Options.Ice.Route == MediaRoute::Lan
            ? 8u
            : static_cast<guint>(std::clamp(S.Options.Video.JitterMs, 10u, 200u));
        g_object_set(S.Rtc, "bundle-policy", GST_WEBRTC_BUNDLE_POLICY_MAX_BUNDLE, "latency",
            EffectiveLatencyMs, nullptr);
        // 深度调优 webrtcbin 内部 rtpjitterbuffer 与 nicesink：
        // 局域网采用 mode=0 (none) + faststart=1（有序包 0.0ms 零等待立即解码）+ latency=8ms 且关闭 drop-on-latency，
        // 彻底避免 Wi-Fi 3~6ms 聚合抖动误杀整组 GOP 导致 1% Low 暴跌至 29fps；公网启用快速 RTX 重传抗弱网。
        g_signal_connect(S.Rtc, "deep-element-added",
            G_CALLBACK(+[](GstBin*, GstBin*, GstElement* Child, gpointer Data)
                {
                    auto& St = *static_cast<EndpointState*>(Data);
                    auto* Factory = gst_element_get_factory(Child);
                    if (!Factory)
                        return;
                    const char* Name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(Factory));
                    if (!Name)
                        return;
                    const bool IsLan = St.Options.Ice.Route == MediaRoute::Lan;
                    if (g_str_equal(Name, "rtpjitterbuffer"))
                    {
                        if (IsLan)
                        {
                            g_object_set(Child, "latency", 6u, "mode", 0, "drop-on-latency", FALSE,
                                "faststart-min-packets", 1u, "do-retransmission", TRUE,
                                "rtx-delay", 3, "rtx-min-delay", 1, "rtx-retry-timeout", 8,
                                "max-misorder-time", 40u, nullptr);
                        }
                        else
                        {
                            g_object_set(Child, "drop-on-latency", FALSE, "faststart-min-packets", 1u,
                                "do-retransmission", TRUE, "rtx-delay", 10, "rtx-retry-timeout", 25,
                                nullptr);
                        }
                    }
                    else if (g_str_equal(Name, "nicesink"))
                    {
                        g_object_set(Child, "sync", FALSE, "async", FALSE, "qos", FALSE,
                            "processing-deadline", static_cast<guint64>(0), nullptr);
                    }
                }),
            &S);
        S.ConfigureIce();
        if (S.Options.Sending)
            S.ConfigureSender();
        else
            S.ConfigureReceiver();
#ifdef _WIN32
        if (S.Options.Audio)
            S.ConfigureAudio();
#endif
        g_signal_connect(S.Rtc, "prepare-data-channel",
            G_CALLBACK(+[](GstElement*, GstWebRTCDataChannel* Channel, gboolean Local, gpointer Data)
                { static_cast<EndpointState*>(Data)->PrepareChannel(Channel, Local != FALSE); }),
            &S);
        g_signal_connect(S.Rtc, "on-data-channel",
            G_CALLBACK(+[](GstElement*, GstWebRTCDataChannel* Channel, gpointer Data)
                { static_cast<EndpointState*>(Data)->PrepareChannel(Channel, false); }),
            &S);
        if (gst_element_set_state(S.Pipeline, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE)
        {
            Poll();
            throw std::runtime_error("media pipeline could not enter READY");
        }
#ifndef _WIN32
        if (auto* Render = static_cast<GstElement*>(S.Options.VideoWindow); !S.Options.Sending && Render)
        {
            // A composed sink can create its actual video sink during NULL -> READY.
            S.Sink = FindElementByType(Render, GST_TYPE_BASE_SINK);
            if (S.Sink)
                g_object_set(S.Sink, "sync", FALSE, "async", FALSE, nullptr);
        }
#endif
        if (S.Options.Sending)
        {
            GstWebRTCDataChannel* Raw = nullptr;
            auto* Structure = gst_structure_new("options", "ordered", G_TYPE_BOOLEAN, TRUE, nullptr);
            g_signal_emit_by_name(S.Rtc, "create-data-channel", ChannelLabel, Structure, &Raw);
            gst_structure_free(Structure);
            auto Channel = Gobject(Raw);
            if (!Channel || !S.Channel)
                throw std::runtime_error("cannot create reliable ordered DataChannel");
            Raw = nullptr;
            Structure = gst_structure_new("options", "ordered", G_TYPE_BOOLEAN, FALSE, "max-retransmits",
                G_TYPE_INT, 0, nullptr);
            g_signal_emit_by_name(S.Rtc, "create-data-channel", MotionLabel, Structure, &Raw);
            gst_structure_free(Structure);
            auto Motion = Gobject(Raw);
        }
        if (gst_element_set_state(S.Pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        {
            Poll();
            throw std::runtime_error("media pipeline could not enter PLAYING");
        }
#ifdef _WIN32
        if (S.NativeCapture)
            S.NativeCapture->Start();
        if (S.DirectTransport)
        {
            if (S.Options.Sending)
                S.StartDirectSenderWorker();
            else
                S.StartDirectReceiverWorker();
        }
#endif
    }

    std::optional<std::uint16_t> Endpoint::DirectLanLocalPort() const
    {
#ifdef _WIN32
        if (State && State->DirectTransport)
            return State->DirectTransport->LocalPort();
#endif
        return {};
    }

    void Endpoint::SetDirectLanPeer(Address Peer)
    {
#ifdef _WIN32
        if (!State || !State->DirectTransport)
            return;
        {
            std::scoped_lock Lock(State->DirectPeerMutex);
            State->PendingDirectPeer = Peer;
        }
        State->DirectForceKeyframe.store(true, std::memory_order_release);
        if (State->DirectSampleEvent)
            SetEvent(State->DirectSampleEvent);
#else
        (void)Peer;
#endif
    }

    void Endpoint::Offer()
    {
        auto& S = *State;
        S.Reply = Action(S.Rtc, "create-offer", "offer", nullptr);
        S.Job = EndpointState::Job::CreateOffer;
    }

    void Endpoint::SetRemote(std::string_view Sdp)
    {
        auto& S = *State;
        const bool IsOffer = !S.Options.Sending;
        auto Parsed = ValidatedSdp(Sdp, S.Options.Peer, !S.Options.Sending, S.Options.Video.Codec,
            S.Options.Audio, S.Options.Ice, S.Options.PeerPorts, S.Options.DirectLanKey.has_value());
#ifndef _WIN32
        if (IsOffer)
            S.SetLinuxReceiveCaps(gst_sdp_message_get_media(Parsed.get(), 0));
#endif
        auto Desc = DescOwner(gst_webrtc_session_description_new(
            IsOffer ? GST_WEBRTC_SDP_TYPE_OFFER : GST_WEBRTC_SDP_TYPE_ANSWER, Parsed.release()));
        S.Reply = Action(S.Rtc, "set-remote-description", nullptr, Desc.get());
        S.Job = IsOffer ? EndpointState::Job::RemoteOffer : EndpointState::Job::RemoteAnswer;
    }

    void Endpoint::Poll()
    {
        auto& S = *State;
#ifdef _WIN32
        const bool CaptureVisible = S.DesiredCursorCapture.load(std::memory_order_relaxed);
        if (CaptureVisible != S.CursorCaptured)
        {
            if (S.NativeCapture)
            {
                if (S.NativeCapture->SetCursorCapture(CaptureVisible))
                    S.CursorCaptured = CaptureVisible;
            }
            else if (S.DesktopSource)
            {
                g_object_set(S.DesktopSource, "show-cursor", CaptureVisible, nullptr);
                S.CursorCaptured = CaptureVisible;
            }
        }
#endif
        if (S.LinkError)
            throw std::runtime_error("a WebRTC media track could not be linked");
        auto Bus = Object(gst_element_get_bus(S.Pipeline));
        while (auto* Message = gst_bus_pop(Bus.get()))
        {
            const auto Type = GST_MESSAGE_TYPE(Message);
            std::string Error;
            bool Av1OpenFailure = false;
            bool PresentationFailure = false;
            if (Type == GST_MESSAGE_ERROR)
            {
                GError* Parsed = nullptr;
                gchar* Debug = nullptr;
                gst_message_parse_error(Message, &Parsed, &Debug);
                const std::unique_ptr<gchar, decltype(&g_free)> DebugOwner(Debug, g_free);
                Av1OpenFailure = S.Options.Sending && S.Options.Video.Codec == VideoCodec::Av1 && Debug &&
                    std::string_view(Debug).find("Failed to open session") != std::string_view::npos;
#ifdef _WIN32
                PresentationFailure = !S.Options.Sending && S.Options.VideoWindow && S.Sink &&
                    GST_MESSAGE_SRC(Message) == GST_OBJECT(S.Sink);
#endif
                if (PresentationFailure)
                {
                    Error = "local video presentation failed [";
                    Error += G_OBJECT_TYPE_NAME(GST_MESSAGE_SRC(Message));
                    if (Parsed)
                    {
                        Error += ":";
                        const auto* Domain = g_quark_to_string(Parsed->domain);
                        Error += Domain ? Domain : "unknown";
                        Error += ":" + std::to_string(Parsed->code);
                    }
                    Error += "]";
                }
                else if (S.Options.Ice.TurnUri.empty())
                {
                    Error = std::string(GST_OBJECT_NAME(GST_MESSAGE_SRC(Message))) + ": " +
                        (Parsed ? Parsed->message : "media pipeline error");
                }
                else
                {
                    // Element type and numeric code identify the failing stage without logging relay URLs or credentials.
                    const std::string_view Element = G_OBJECT_TYPE_NAME(GST_MESSAGE_SRC(Message));
                    Error = "TURN media pipeline error [" + std::string(Element) + ":" +
                        std::to_string(Parsed ? Parsed->code : 0);
                    if (Element.starts_with("GstNv") && Debug)
                    {
                        const std::string_view Details = Debug;
                        for (const auto& [Text, Stage] :
                            {std::pair{"Failed to init encoder", "init"}, {"Failed to open session", "open"},
                                {"Failed to create internal pool", "pool"},
                                {"Failed to set output state", "output"},
                                {"Failed to lock bitstream", "bitstream"}, {"Failed to set format", "format"},
                                {"Failed to encode", "encode"},
                                {"Failed to find associated codec frame", "frame"}})
                        {
                            if (Details.find(Text) != Details.npos)
                            {
                                Error += ":" + std::string(Stage);
                                break;
                            }
                        }
                        if (const auto Start = Details.find("NV_ENC_ERR_"); Start != Details.npos)
                        {
                            const auto Code = Details.substr(Start);
                            const auto End = Code.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789");
                            Error += ":" + std::string(Code.substr(0, std::min(End, std::size_t{64})));
                        }
                    }
                    Error += "]";
                }
                g_clear_error(&Parsed);
            }
            else if (Type == GST_MESSAGE_EOS)
            {
                Error = "video source ended";
            }
            else if (Type == GST_MESSAGE_LATENCY)
            {
                gst_bin_recalculate_latency(GST_BIN(S.Pipeline));
            }
            else if (Type == GST_MESSAGE_HAVE_CONTEXT)
            {
                GstContext* Context = nullptr;
                gst_message_parse_have_context(Message, &Context);
                if (Context)
                {
                    const auto* Props = gst_context_get_structure(Context);
                    if (const auto* Device = gst_structure_get_string(Props, "description"))
                        S.Device = Device;
                    gst_context_unref(Context);
                }
            }
            gst_message_unref(Message);
            if (Av1OpenFailure)
                throw Av1EncoderOpenError(Error);
            if (PresentationFailure)
                throw VideoPresentationError(Error);
            if (!Error.empty())
                throw std::runtime_error(Error);
        }
        if (Connected())
        {
            if (S.Options.Sending && !S.RequestedKeyframe && DataReady()
#ifdef _WIN32
                && !S.DirectTransport
#endif
            )
            {
                auto Output = Object(gst_element_get_static_pad(S.MediaElement, "src"));
                gst_pad_send_event(Output.get(),
                    gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 0));
#ifdef _WIN32
                // A static WGC source may have delivered its only frame before WebRTC was ready.
                if (S.NativeCapture)
                    S.NativeCapture->ReplayLastFrame();
#endif
                S.RequestedKeyframe = true;
            }
            S.SampleNetwork();
        }
        auto Pending = S.Reply;
        if (!Pending)
            return;
        std::scoped_lock Lock(Pending->Mutex);
        if (!Pending->Done)
            return;
        if (!Pending->Error.empty())
            throw std::runtime_error(Pending->Error);
        const auto Completed = S.Job;
        S.Job = EndpointState::Job::None;
        S.Reply.reset();
        if (Completed == EndpointState::Job::RemoteOffer)
        {
            S.Reply = Action(S.Rtc, "create-answer", "answer", nullptr);
            S.Job = EndpointState::Job::CreateAnswer;
        }
        else if (Completed == EndpointState::Job::CreateOffer ||
            Completed == EndpointState::Job::CreateAnswer)
        {
            S.Reply = Action(S.Rtc, "set-local-description", nullptr, Pending->Description);
            S.Job = EndpointState::Job::LocalSet;
        }
        else if (Completed == EndpointState::Job::LocalSet)
        {
            S.LocalSet = true;
        }
    }

#ifdef _WIN32
    bool Endpoint::SwitchMonitor(std::uintptr_t Monitor, unsigned Width, unsigned Height)
    {
        auto& S = *State;
        if (!S.Options.Sending || !Monitor || !S.Video || !S.MediaElement || S.Options.CaptureHdr)
            return false;
        const unsigned CleanW = Width >= 64u ? (Width & ~1u) : S.Options.Video.MaxWidth;
        const unsigned CleanH = Height >= 64u ? (Height & ~1u) : S.Options.Video.MaxHeight;
        const bool SizeChanged = CleanW != S.Options.Video.MaxWidth || CleanH != S.Options.Video.MaxHeight;
        bool Switched = false;
        if (S.NativeCapture)
        {
            const auto PrevVideo = S.Options.Video;
            if (SizeChanged)
            {
                auto Next = S.Options.Video;
                Next.MaxWidth = CleanW;
                Next.MaxHeight = CleanH;
                if (auto Filter = Object(gst_bin_get_by_name(GST_BIN(S.Video), "video_format")))
                {
                    if (auto Caps = decltype(S.LastCaps)(
                            gst_caps_from_string(S.RawVideoCaps(Next).c_str()), gst_caps_unref))
                    {
                        g_object_set(Filter.get(), "caps", Caps.get(), nullptr);
                    }
                }
                S.Options.Video.MaxWidth = CleanW;
                S.Options.Video.MaxHeight = CleanH;
            }
            Switched = S.NativeCapture->SwitchMonitor(Monitor, CleanW, CleanH);
            if (!Switched && SizeChanged)
            {
                // 切屏失败时立即回滚 video_format 与 Options.Video，防止活流分辨率失配
                S.Options.Video = PrevVideo;
                if (auto Filter = Object(gst_bin_get_by_name(GST_BIN(S.Video), "video_format")))
                {
                    if (auto OldCaps = decltype(S.LastCaps)(
                            gst_caps_from_string(S.RawVideoCaps(PrevVideo).c_str()), gst_caps_unref))
                    {
                        g_object_set(Filter.get(), "caps", OldCaps.get(), nullptr);
                    }
                }
            }
        }
        if (!Switched)
            return false;
        S.Options.Monitor = Monitor;
        // 立即向编码器注入单帧 IDR 关键帧，使主控端 <20ms 无感出画
        if (auto SinkPad = Object(gst_element_get_static_pad(S.MediaElement, "sink")))
        {
            gst_pad_send_event(SinkPad.get(),
                gst_video_event_new_downstream_force_key_unit(GST_CLOCK_TIME_NONE, GST_CLOCK_TIME_NONE,
                    GST_CLOCK_TIME_NONE, TRUE, 0));
        }
        return true;
    }

    std::shared_ptr<const VideoStill> Endpoint::CopyVideoStill(bool FullResolution) const
    {
        const auto& S = *State;
        if (S.Options.Sending || S.Options.Video.Color == VideoColor::Hdr10 || !S.Sink ||
            !GST_IS_BASE_SINK(S.Sink))
            return {};
        const std::unique_ptr<GstSample, decltype(&gst_sample_unref)> Sample(
            gst_base_sink_get_last_sample(GST_BASE_SINK(S.Sink)), gst_sample_unref);
        GstVideoInfo Input{}, Output{};
        if (!Sample || !gst_sample_get_caps(Sample.get()) ||
            !gst_video_info_from_caps(&Input, gst_sample_get_caps(Sample.get())))
            return {};
        const auto Size = FullResolution
            ? Rect{0, 0, Input.width, Input.height}
            : FitVideo({0, 0, std::min(Input.width, 1920), std::min(Input.height, 1080)},
                  Input.width, Input.height);
        if (Size.Width < 2 || Size.Height < 2 ||
            !gst_video_info_set_format(&Output, GST_VIDEO_FORMAT_BGRA, Size.Width, Size.Height))
            return {};
        Output.fps_n = Input.fps_n;
        Output.fps_d = Input.fps_d;
        Output.par_n = Input.par_n;
        Output.par_d = Input.par_d;
        const std::unique_ptr<GstVideoConverter, decltype(&gst_video_converter_free)> Converter(
            gst_video_converter_new(&Input, &Output, nullptr), gst_video_converter_free);
        if (!Converter)
            return {};

        struct Mapping
        {
            GstVideoFrame Frame{};
            bool Mapped = false;

            ~Mapping()
            {
                if (Mapped)
                    gst_video_frame_unmap(&Frame);
            }
        };

        Mapping Source;
        auto* Buffer = gst_sample_get_buffer(Sample.get());
        if (!Buffer)
            return {};
        Source.Mapped = gst_video_frame_map(&Source.Frame, &Input, Buffer, GST_MAP_READ);
        if (!Source.Mapped)
            return {};
        auto Still = std::make_shared<VideoStill>();
        Still->Width = Size.Width;
        Still->Height = Size.Height;
        Still->Pixels.resize(Output.size);
        const std::unique_ptr<GstBuffer, decltype(&gst_buffer_unref)> OutputBuffer(
            gst_buffer_new_wrapped_full(static_cast<GstMemoryFlags>(0), Still->Pixels.data(), Output.size, 0,
                Output.size, nullptr, nullptr),
            gst_buffer_unref);
        if (!OutputBuffer || Output.stride[0] != Size.Width * 4 || Output.offset[0] != 0)
            return {};
        Mapping Target;
        Target.Mapped = gst_video_frame_map(&Target.Frame, &Output, OutputBuffer.get(), GST_MAP_WRITE);
        if (!Target.Mapped)
            return {};
        gst_video_converter_frame(Converter.get(), &Source.Frame, &Target.Frame);
        return Still;
    }

    bool Endpoint::StartRecording(const std::filesystem::path& OutputPath)
    {
        auto& S = *State;
        if (S.Options.Sending || !S.MediaElement || !HasFactory("mp4mux"))
            return false;
        S.StopRecordingInternal();
        std::error_code FsErr;
        if (!OutputPath.parent_path().empty())
            std::filesystem::create_directories(OutputPath.parent_path(), FsErr);
        const auto Codec = S.Options.Video.Codec;
        auto LiveCaps = std::unique_ptr<GstCaps, decltype(&gst_caps_unref)>(nullptr, gst_caps_unref);
        if (auto DecSink = Object(gst_element_get_static_pad(S.MediaElement, "sink")))
            LiveCaps.reset(gst_pad_get_current_caps(DecSink.get()));
        if (!LiveCaps)
            return false;

        const auto* Parser = Codec == VideoCodec::Av1 ? "av1parse"
            : Codec == VideoCodec::Hevc               ? "h265parse"
                                                      : "h264parse";
        const auto* OutputCaps = Codec == VideoCodec::Av1 ? "video/x-av1"
            : Codec == VideoCodec::Hevc                   ? "video/x-h265,stream-format=hvc1"
                                                          : "video/x-h264,stream-format=avc";
        auto Pipe = Object(gst_pipeline_new("lanremote-record"));
        auto Src = Object(gst_element_factory_make("appsrc", "recsrc"));
        auto Parse = Object(gst_element_factory_make(Parser, "recparse"));
        auto CapsFilter = Object(gst_element_factory_make("capsfilter", "reccaps"));
        auto Mux = Object(gst_element_factory_make("mp4mux", "recmux"));
        auto FileSink = Object(gst_element_factory_make("filesink", "recsink"));
        if (!Pipe || !Src || !Parse || !CapsFilter || !Mux || !FileSink)
            return false;
        const auto PathUtf8 = OutputPath.u8string();
        const std::string Location(reinterpret_cast<const char*>(PathUtf8.data()), PathUtf8.size());
        g_object_set(Src.get(), "is-live", FALSE, "format", GST_FORMAT_TIME, "do-timestamp", FALSE,
            "caps", LiveCaps.get(), nullptr);
        if (auto OutCaps = std::unique_ptr<GstCaps, decltype(&gst_caps_unref)>(
                gst_caps_from_string(OutputCaps), gst_caps_unref))
        {
            g_object_set(CapsFilter.get(), "caps", OutCaps.get(), nullptr);
        }
        g_object_set(Mux.get(), "fragment-duration", 1000u, nullptr);
        g_object_set(FileSink.get(), "location", Location.c_str(), nullptr);
        auto* RawSrc = Src.release();
        auto* RawParse = Parse.release();
        auto* RawCaps = CapsFilter.release();
        auto* RawMux = Mux.release();
        auto* RawSink = FileSink.release();
        gst_bin_add_many(GST_BIN(Pipe.get()), RawSrc, RawParse, RawCaps, RawMux, RawSink, nullptr);
        if (!gst_element_link_many(RawSrc, RawParse, RawCaps, RawMux, RawSink, nullptr))
            return false;
        if (gst_element_set_state(Pipe.get(), GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        {
            gst_element_set_state(Pipe.get(), GST_STATE_NULL);
            return false;
        }
        {
            std::scoped_lock Lock(S.RecordMutex);
            S.RecordPipeline = Pipe.release();
            S.RecordSrc = static_cast<GstElement*>(g_object_ref(RawSrc));
            S.RecordStartedAt = Clock::now();
            S.RecordLastPli = S.RecordStartedAt;
            S.RecordBasePts = GST_CLOCK_TIME_NONE;
            if (S.LastKeyframeBuf)
            {
                // 立即写入缓存的最近关键帧作为第 0 帧，即使录屏期间画面完全静止也能产出 100% 有效可播 MP4！
                auto* Seed = gst_buffer_copy(S.LastKeyframeBuf);
                GST_BUFFER_PTS(Seed) = 0;
                GST_BUFFER_DTS(Seed) = 0;
                GST_BUFFER_DURATION(Seed) = GST_SECOND / std::max(1u, S.Options.Video.Fps ? S.Options.Video.Fps : 60u);
                S.RecordBasePts = 0;
                S.RecordWaitKeyframe = false;
                gst_app_src_push_buffer(GST_APP_SRC(S.RecordSrc), Seed);
            }
            else
            {
                S.RecordWaitKeyframe = true;
            }
            S.RecordingActive.store(true, std::memory_order_release);
        }
        // 通过 decoder sink pad 的 push_event 向上游推送 Force-Key-Unit（触发 RTCP PLI），使录制 MP4 首帧即清晰可播。
        if (auto DecSink = Object(gst_element_get_static_pad(S.MediaElement, "sink")))
        {
            const auto PliSeq = S.RecordPliCount.fetch_add(1, std::memory_order_relaxed);
            gst_pad_push_event(DecSink.get(),
                gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, PliSeq));
        }
        return true;
    }

    void Endpoint::StopRecording()
    {
        State->StopRecordingInternal();
    }

    bool Endpoint::IsRecording() const
    {
        return State->RecordingActive.load(std::memory_order_acquire);
    }
#endif

    void Endpoint::BeginClose()
    {
        auto& MediaState = *State;
        if (MediaState.Stopping.exchange(true) || !MediaState.Rtc)
            return;
        if (g_signal_lookup("close", G_OBJECT_TYPE(MediaState.Rtc)))
        {
            MediaState.CloseReply = Action(MediaState.Rtc, "close", nullptr);
        }
    }

    bool Endpoint::CloseComplete() const
    {
        const auto& Reply = State->CloseReply;
        if (!Reply)
            return true;
        std::scoped_lock Lock(Reply->Mutex);
        return Reply->Done;
    }

    bool Endpoint::CanChangeVideoFormat() const
    {
#ifdef _WIN32
        return State->CanChangeVideoFormat();
#else
        return false;
#endif
    }

    bool Endpoint::ChangeVideoFormat(const VideoFormat& Format)
    {
#ifdef _WIN32
        auto& MediaState = *State;
        if (!MediaState.CanChangeVideoFormat())
            return false;
        auto Next = MediaState.Options.Video;
        const bool SizeChanged = Next.MaxWidth != Format.Width || Next.MaxHeight != Format.Height;
        const bool FormatChanged = SizeChanged || Next.Fps != Format.Fps;
        Next.MaxWidth = Format.Width;
        Next.MaxHeight = Format.Height;
        Next.Fps = Format.Fps;
        if (FormatChanged)
        {
            auto Filter = Object(gst_bin_get_by_name(GST_BIN(MediaState.Video), "video_format"));
            auto Caps = decltype(MediaState.LastCaps)(
                gst_caps_from_string(MediaState.RawVideoCaps(Next).c_str()), gst_caps_unref);
            if (!Filter || !Caps)
                return false;
            // The software path downloads and converts the texture before the encoder.
            auto Output = Object(gst_element_get_static_pad(Filter.get(), "src"));
            if (!Output || !gst_pad_peer_query_accept_caps(Output.get(), Caps.get()))
                return false;
            g_object_set(Filter.get(), "caps", Caps.get(), nullptr);
            if (MediaState.NativeCapture)
                MediaState.NativeCapture->UpdateFormat(Next.Fps, SizeChanged);
            MediaState.RequestedKeyframe = false;
        }
        MediaState.Options.Video.MaxWidth = Next.MaxWidth;
        MediaState.Options.Video.MaxHeight = Next.MaxHeight;
        MediaState.Options.Video.Fps = Next.Fps;
        MediaState.Options.Video.Kbps = Format.Kbps;
        MediaState.DesiredFps.store(std::max(1u, Next.Fps), std::memory_order_release);
        MediaState.DesiredKbps.store(Format.Kbps, std::memory_order_release);
        if (Format.Kbps >= 50000u && MediaState.Options.Ice.Route == MediaRoute::Lan)
            MediaState.Options.Video.NetworkKbps = 0;
        MediaState.SetBitrate(Format.Kbps);
        return true;
#else
        (void)Format;
        return false;
#endif
    }

    void Endpoint::AllowVideoFormat(const VideoFormat& Format)
    {
#ifdef _WIN32
        auto& MediaState = *State;
        auto Filter = Object(!MediaState.Options.Sending
                ? gst_bin_get_by_name(GST_BIN(MediaState.Video), "receive_format")
                : nullptr);
        if (!Filter)
            return;
        MediaState.ReceiveWidthLimit = std::max(MediaState.ReceiveWidthLimit, Format.Width);
        MediaState.ReceiveHeightLimit = std::max(MediaState.ReceiveHeightLimit, Format.Height);
        const auto* Media = MediaState.Options.Video.Codec == VideoCodec::Av1 ? "video/x-av1"
            : MediaState.Options.Video.Codec == VideoCodec::Hevc              ? "video/x-h265"
                                                                              : "video/x-h264";
        // Accept the old format while the sender fits the new size to the physical display.
        const auto Limits = std::string(Media) + ",width=(int)[16," +
            std::to_string(MediaState.ReceiveWidthLimit) + "],height=(int)[16," +
            std::to_string(MediaState.ReceiveHeightLimit) + "]";
        auto Caps = decltype(MediaState.LastCaps)(gst_caps_from_string(Limits.c_str()), gst_caps_unref);
        g_object_set(Filter.get(), "caps", Caps.get(), nullptr);
#else
        (void)Format;
#endif
    }

    std::optional<std::uint16_t> Endpoint::LocalUdpPort() const
    {
        const auto& S = *State;
        if (!S.LocalSet || S.Options.Ice.Route != MediaRoute::Internet)
            return {};
        GstWebRTCSessionDescription* Raw = nullptr;
        g_object_get(S.Rtc, "local-description", &Raw, nullptr);
        auto Description = DescOwner(Raw);
        if (!Description)
            return {};
        const auto* Media = gst_sdp_message_get_media(Description->sdp, 0);
        if (!Media)
            return {};
        for (guint I = 0; I < gst_sdp_media_attributes_len(Media); ++I)
        {
            const auto* Attribute = gst_sdp_media_get_attribute(Media, I);
            if (std::string_view(Attribute->key) != "candidate" || !Attribute->value ||
                !ValidHostCandidate(Attribute->value, S.Options.Local))
                continue;
            std::istringstream Fields(Attribute->value);
            std::string Part;
            for (unsigned J = 0; J < 5; ++J)
                Fields >> Part;
            unsigned Port{};
            if (Fields >> Port && Port >= FirstMediaPort && Port <= LastMediaPort)
                return static_cast<std::uint16_t>(Port);
        }
        return {};
    }

    std::optional<std::string> Endpoint::LocalDescription(std::optional<Address> Mapped)
    {
        Poll();
        auto& S = *State;
        if (!S.LocalSet)
            return {};
        GstWebRTCICEGatheringState Gathering = GST_WEBRTC_ICE_GATHERING_STATE_NEW;
        g_object_get(S.Rtc, "ice-gathering-state", &Gathering, nullptr);
        const bool Complete = Gathering == GST_WEBRTC_ICE_GATHERING_STATE_COMPLETE;
        // The LAN profile bundles every track onto the authenticated interface's UDP host candidate.
        // Advertise that candidate as soon as it is present. STUN and TURN can yield later candidates.
        if (!Complete && S.Options.Ice.Route != MediaRoute::Lan)
            return {};
        GstWebRTCSessionDescription* Raw = nullptr;
        g_object_get(S.Rtc, "local-description", &Raw, nullptr);
        auto Description = DescOwner(Raw);
        if (!Description)
            return {};
        unsigned Count = KeepPeerCandidates(Description->sdp, S.Options.Local, S.Options.Ice);
        if (Mapped && S.Options.Ice.Route == MediaRoute::Internet && Mapped->Ip.IsPublicUnicast() &&
            Count < 4)
        {
            if (const auto Port = LocalUdpPort())
            {
                const auto Candidate = "987432 1 UDP 1694498815 " + Mapped->Ip.Str() + ' ' +
                    std::to_string(Mapped->Port) + " typ srflx raddr " + S.Options.Local.Str() + " rport " +
                    std::to_string(*Port);
                auto* First = const_cast<GstSDPMedia*>(gst_sdp_message_get_media(Description->sdp, 0));
                if (First && gst_sdp_media_add_attribute(First, "candidate", Candidate.c_str()) == GST_SDP_OK)
                    ++Count;
            }
        }
        if (!Count)
        {
            if (!Complete)
                return {};
            throw std::runtime_error("the WebRTC path has no approved local ICE candidate");
        }
        auto Result = OwnedString(gst_sdp_message_as_text(Description->sdp));
        ValidatedSdp(Result, S.Options.Local, S.Options.Sending, S.Options.Video.Codec, S.Options.Audio,
            S.Options.Ice, S.Options.PeerPorts, S.Options.DirectLanKey.has_value());
        return Result;
    }

    bool Endpoint::DataReady() const
    {
        return State->ChannelIsOpen.load(std::memory_order_acquire);
    }

    InputSendResult Endpoint::Send(Input Event)
    {
        auto& S = *State;
        if (S.Options.Sending || S.Stopping.load(std::memory_order_acquire))
            return InputSendResult::Unavailable;
        if (!S.ChannelIsOpen.load(std::memory_order_acquire))
            return InputSendResult::Unavailable;
        // 在锁内增加 GObject 引用计数，彻底消除与 ~EndpointState() 并发释放造成的悬空指针竞态。
        std::unique_ptr<GstWebRTCDataChannel, void (*)(GstWebRTCDataChannel*)> Reliable(nullptr,
            [](GstWebRTCDataChannel* P) { g_object_unref(P); });
        std::unique_ptr<GstWebRTCDataChannel, void (*)(GstWebRTCDataChannel*)> MotionChannel(nullptr,
            [](GstWebRTCDataChannel* P) { g_object_unref(P); });
        {
            std::scoped_lock Lock(S.Mutex);
            if (!S.Channel || !S.ChannelIsOpen.load(std::memory_order_acquire))
                return InputSendResult::Unavailable;
            Reliable.reset(static_cast<GstWebRTCDataChannel*>(g_object_ref(S.Channel)));
            if (Event.Kind == InputKind::Move && S.MotionChannel &&
                S.MotionIsOpen.load(std::memory_order_acquire))
                MotionChannel.reset(static_cast<GstWebRTCDataChannel*>(g_object_ref(S.MotionChannel)));
        }
        std::scoped_lock Lock(S.InputMutex);
        const auto Value = EncodeInput(Event);
        if (MotionChannel)
        {
            S.UnconfirmedPointer = Event;
            std::array<std::uint8_t, InputSize + 8> Packet{};
            // Superseded absolute positions may be dropped. A click or wheel still carries its position.
            if (BufferedInput(MotionChannel.get()) >= 2 * Packet.size())
                return InputSendResult::Sent;
            std::ranges::copy(Value, Packet.begin());
            auto Bytes = std::span(Packet);
            WriteSequence(Bytes.subspan<InputSize, 4>(), S.InputEpoch);
            WriteSequence(Bytes.last<4>(), ++S.MotionSequence);
            if (SendInputPacket(MotionChannel.get(), Packet))
                return InputSendResult::Sent;
        }
        const bool Motion = Event.Kind == InputKind::Move || Event.Kind == InputKind::RelativeMove ||
            Event.Kind == InputKind::RawRelativeMove;
        const guint64 Limit = S.Options.Video.JitterMs <= 25 ? (Motion ? 256u : 4096u) : 32768u;
        if (BufferedInput(Reliable.get()) > Limit)
        {
            // 高频绝对移动在 SCTP 回退拥塞时可合并覆盖，绝不返回 Backpressured 堵死后续点击/按键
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
                return InputSendResult::Unavailable;
            S.UnconfirmedPointer.reset();
        }
        else if (!SendInputPacket(Reliable.get(), Value))
            return InputSendResult::Unavailable;
        if (Event.Kind == InputKind::Release || Event.Kind == InputKind::DisplayTarget ||
            Event.Kind == InputKind::Move)
            S.UnconfirmedPointer.reset();
        ++S.InputEpoch;
        return InputSendResult::Sent;
    }

    bool Endpoint::Connected() const
    {
        GstWebRTCPeerConnectionState Status = GST_WEBRTC_PEER_CONNECTION_STATE_NEW;
        g_object_get(State->Rtc, "connection-state", &Status, nullptr);
        return Status == GST_WEBRTC_PEER_CONNECTION_STATE_CONNECTED;
    }

    bool Endpoint::HasVideoFrame() const
    {
        return State->Frames.load(std::memory_order_relaxed) != 0;
    }

#ifdef _WIN32
    bool Endpoint::UsesDesktopDuplication() const
    {
        const auto& S = *State;
        if (!S.DesktopSource)
            return false;
        // GstD3D11ScreenCaptureAPI uses 0 for Desktop Duplication. The source
        // can update this property at startup when it falls back to WGC.
        gint Api = 0;
        if (S.HasCaptureApi)
            g_object_get(S.DesktopSource, "capture-api", &Api, nullptr);
        return Api == 0;
    }
#endif

    void Endpoint::SetThrottleFps(unsigned Fps)
    {
        if (!State)
            return;
        if (State->NativeCapture)
            State->NativeCapture->SetThrottleFps(Fps);
        if ((Fps == 0 || Fps >= 60) && State->Options.Sending && State->MediaElement)
        {
            if (auto SinkPad = Object(gst_element_get_static_pad(State->MediaElement, "sink")))
            {
                gst_pad_send_event(SinkPad.get(),
                    gst_video_event_new_downstream_force_key_unit(GST_CLOCK_TIME_NONE, GST_CLOCK_TIME_NONE,
                        GST_CLOCK_TIME_NONE, TRUE, 0));
            }
        }
    }

    void Endpoint::Expose()
    {
        if (State && State->Sink && GST_IS_VIDEO_OVERLAY(State->Sink))
            gst_video_overlay_expose(GST_VIDEO_OVERLAY(State->Sink));
    }

    void Endpoint::MuteAudio(bool Muted)
    {
        if (State->AudioOutput)
            g_object_set(State->AudioOutput, "mute", Muted, nullptr);
    }

    Stats Endpoint::ReadStats() const
    {
        auto& S = *State;
        Stats Result;
#ifdef _WIN32
        if (S.NativeCapture || S.DesktopSource)
            Result.CaptureCursor = S.CursorCaptured;
#endif
        Result.Frames = S.Frames;
        Result.RtpBytes = S.RtpBytes;
        Result.AudioBuffers = S.AudioBuffers;
        const auto Stamp = [](const auto& Marker) -> std::optional<Clock::time_point>
        {
            if (const auto Tick = Marker.load(std::memory_order_relaxed))
                return Clock::time_point(Clock::duration(Tick));
            return {};
        };
        Result.FirstFrame = Stamp(S.FirstFrameTick);
        Result.FirstCapture = Stamp(S.CaptureTick);
        Result.FirstKeyframe = Stamp(S.KeyframeTick);
        Result.FirstRtp = Stamp(S.RtpTick);
        Result.FirstDecode = Stamp(S.DecodeTick);
        Result.CaptureFrames = S.CaptureFrames.load(std::memory_order_acquire);
        Result.CodecFrames = S.CodecFrames.load(std::memory_order_relaxed);
        const auto CaptureSize = S.CaptureFrameSize.load(std::memory_order_relaxed);
        Result.CaptureWidth = CaptureSize >> 16;
        Result.CaptureHeight = CaptureSize & 65535u;
#ifndef _WIN32
        if (Result.FirstDecode && S.Backend.empty())
        {
            auto Decoder = Object(FindElementByType(S.Video, GST_TYPE_VIDEO_DECODER));
            if (Decoder)
            {
                if (const auto* Name = gst_element_get_metadata(Decoder.get(), GST_ELEMENT_METADATA_LONGNAME))
                    S.Backend = Name;
            }
        }
#endif
        Result.Backend = S.Backend;
#ifdef _WIN32
        if (S.DesktopSource)
            Result.Backend.insert(0, UsesDesktopDuplication() ? "DXGI / " : "WGC / ");
#endif
        Result.Device = S.Device;
        Result.TargetKbps = S.TargetKbps.load(std::memory_order_relaxed);
        Result.AvailableKbps = S.AvailableBps / 1000u;
        {
            Result.FastPointer = S.MotionIsOpen.load(std::memory_order_acquire);
        }
        Result.MediaRttMs = S.NetworkStats->Rtt;
        Result.JitterMs = S.NetworkStats->Jitter;
        Result.PacketsLost = S.NetworkStats->Lost;
        Result.PacketsReceived = S.NetworkStats->Received;
        auto Pad = Object(gst_element_get_static_pad(S.MediaElement, S.Options.Sending ? "sink" : "src"));
        auto Caps = decltype(S.LastCaps)(gst_pad_get_current_caps(Pad.get()), gst_caps_unref);
        if (Caps != S.LastCaps)
        {
            S.LastCaps = std::move(Caps);
            S.CapsText = S.LastCaps ? OwnedString(gst_caps_to_string(S.LastCaps.get())) : std::string{};
            gint Width = 0, Height = 0;
            if (S.LastCaps && gst_caps_get_size(S.LastCaps.get()))
            {
                const auto* Info = gst_caps_get_structure(S.LastCaps.get(), 0);
                gst_structure_get_int(Info, "width", &Width);
                gst_structure_get_int(Info, "height", &Height);
            }
            S.CapsWidth = static_cast<unsigned>(std::max(0, Width));
            S.CapsHeight = static_cast<unsigned>(std::max(0, Height));
        }
        Result.Caps = S.CapsText;
        Result.Width = S.CapsWidth;
        Result.Height = S.CapsHeight;
#ifdef _WIN32
        if (!S.Options.Sending)
        {
            const auto FrameSize = S.ReceivedFrameSize.load(std::memory_order_relaxed);
            Result.Frames = S.Frames.load(std::memory_order_relaxed);
            Result.FirstFrame = Stamp(S.FirstFrameTick);
            Result.Width = FrameSize >> 16;
            Result.Height = FrameSize & 65535u;
        }
#endif
        if (S.Sink)
        {
            auto* SinkStats = gst_base_sink_get_stats(GST_BASE_SINK(S.Sink));
            gst_structure_get_uint64(SinkStats, "dropped", &Result.Dropped);
            gst_structure_free(SinkStats);
        }
#ifdef _WIN32
        Result.Dropped += S.DirectDropped.load(std::memory_order_relaxed);
#endif
        Result.ActiveFps = S.ComputeActiveFps();
        return Result;
    }

} // namespace lr::media
