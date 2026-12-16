#pragma once

/** @file
 * @brief 定义 Endpoint PIMPL 内部状态 EndpointState 及跨编译单元共享的 WebRTC 异步承诺与网络采样结构。
 */

#include <LanRemote/Media/Endpoint.hpp>
#include <LanRemote/Media/Detail/FrameActivity.hpp>
#include <LanRemote/Media/Detail/FrameProgress.hpp>
#include <LanRemote/Media/Detail/GstHelpers.hpp>

#ifdef _WIN32
#include <LanRemote/Media/DirectLan.hpp>
#include <LanRemote/Media/Detail/HdrCapture.hpp>
#include <LanRemote/Media/Detail/NativeDxgiPresenter.hpp>
#include <LanRemote/Media/Detail/WinThreadPolicy.hpp>
#else
#include <semaphore>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace lr::media
{
    namespace detail
    {
        inline constexpr char TwccUri[] =
            "http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01";

        /** @brief 承载 webrtcbin 异步 Promise 回调结果。 */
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
                {
                    gst_webrtc_session_description_free(Description);
                }
            }
        };

        /** @brief 承载异步 WebRTC/直连传输链路质量采样。 */
        struct NetworkMeasurements
        {
            std::atomic<double> Rtt{-1.0};
            std::atomic<double> Jitter{-1.0};
            std::atomic<std::int64_t> Lost{-1};
            std::atomic<std::uint64_t> Received{0};
        };

        /** @brief 向 webrtcbin 发射带 GstPromise 的异步信号并返回共享结果句柄。 */
        template<class... Args>
        [[nodiscard]] auto EmitWebRtcAction(GstElement* Target, const char* Name,
            const char* ResultKey, Args... Arguments)
            -> std::shared_ptr<PromiseReply>
        {
            auto Result = std::make_shared<PromiseReply>();
            Result->ResultKey = ResultKey;
            auto* Data = new std::shared_ptr<PromiseReply>(Result);
            auto* Promise = gst_promise_new_with_change_func(
                [](GstPromise* Completed, gpointer UserData)
                {
                    auto& Reply = **static_cast<std::shared_ptr<PromiseReply>*>(UserData);
                    std::scoped_lock Lock(Reply.Mutex);
                    const auto Status = gst_promise_wait(Completed);
                    const auto* Structure =
                        Status == GST_PROMISE_RESULT_REPLIED ? gst_promise_get_reply(Completed) : nullptr;
                    if (Status != GST_PROMISE_RESULT_REPLIED)
                    {
                        Reply.Error = "WebRTC action was interrupted";
                    }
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
                        {
                            gst_structure_get(Structure, Reply.ResultKey,
                                GST_TYPE_WEBRTC_SESSION_DESCRIPTION, &Reply.Description, nullptr);
                        }
                        if (!Reply.Description)
                        {
                            Reply.Error = "WebRTC produced no session description";
                        }
                    }
                    Reply.Done = true;
                },
                Data,
                [](gpointer Owned)
                {
                    delete static_cast<std::shared_ptr<PromiseReply>*>(Owned);
                });
            g_signal_emit_by_name(Target, Name, Arguments..., Promise);
            gst_promise_unref(Promise);
            return Result;
        }
    } // namespace detail

    /** @brief Endpoint 内部 PIMPL 状态，由 Media 各职责编译单元协同操作。 */
    struct Endpoint::EndpointState
    {
        /** @brief WebRTC SDP 异步协商状态机阶段。 */
        enum class SignalingJob
        {
            None,
            RemoteOffer,
            RemoteAnswer,
            CreateOffer,
            CreateAnswer,
            LocalSet
        };

        /** @brief 缓存早于可靠代次到达的最新鼠标移动事件。 */
        struct QueuedMotion
        {
            std::uint32_t Epoch = 0;
            Input Event{};
        };

        explicit EndpointState(media::Options Config);
        ~EndpointState();

        EndpointState(const EndpointState&) = delete;
        EndpointState& operator=(const EndpointState&) = delete;

        [[nodiscard]] static auto FrameTime() noexcept -> std::int64_t
        {
            return std::chrono::duration_cast<std::chrono::microseconds>(
                Clock::now().time_since_epoch()).count();
        }

        /** @brief 同一个视频 pad 串行记录。新帧已经发布后才允许同步通知。 */
        auto RecordActiveFrameTime(bool NotifyUi) noexcept -> void
        {
            if (Activity.Record(FrameTime(), NotifyUi && Options.OnFrameActivity))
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

        /** @brief 仅在首次触发时原子记录单调时钟刻度。 */
        static auto MarkFirst(std::atomic<Clock::duration::rep>& Tick) noexcept
            -> void
        {
            if (Tick.load(std::memory_order_relaxed))
            {
                return;
            }
            Clock::duration::rep Missing = 0;
            Tick.compare_exchange_strong(Missing, Clock::now().time_since_epoch().count(),
                std::memory_order_relaxed);
        }

#ifdef _WIN32
        /** @brief 解码前热路径零锁检查录屏标志，仅在录屏激活时转发给录屏管线。 */
        auto ObserveEncodedBuffer(GstBuffer* EncodedBuffer)
            -> void
        {
            if (!EncodedBuffer || !RecordingActive.load(std::memory_order_acquire))
            {
                return;
            }
            FeedRecorder(EncodedBuffer);
        }

        /** @brief 返回当前发送端是否支持在线修改视频格式。 */
        [[nodiscard]] auto CanChangeVideoFormat() const noexcept
            -> bool
        {
            return Options.Sending && !Options.CaptureHdr && !Options.Video.VirtualDisplay;
        }
#endif

        // 核心管线、探针与码率控制（Endpoint.cpp）
        auto WatchCodec(GstElement* Target, const char* PadName) -> void;
        auto WatchCapture(GstElement* Capture) -> void;
        auto Watch(GstElement* Target, const char* PadName, bool Bytes) -> void;
        auto LinkSender(GstElement* Branch, GstPad*& Requested) -> void;
        auto ConfigureSender() -> void;
#ifndef _WIN32
        auto ConfigureLinuxVideo() -> void;
#endif
        auto ConfigureReceiver() -> void;
#ifdef _WIN32
        auto ConfigureAudio() -> void;
#endif
        auto SetBitrate(unsigned NextKbps) -> void;

        // ICE / SDP / 网络拥塞与信令状态机（IceSdp.cpp / EncoderControl.cpp）
        auto ConfigureIce() -> void;
        auto ConfigureWebRtcTuning() -> void;
        auto ConfigureCongestionControl() -> void;
        auto AttachReceiverPadLink() -> void;
#ifndef _WIN32
        auto SetLinuxReceiveCaps(const GstSDPMedia* Offer) -> void;
#endif
        auto SampleNetwork() -> void;
        auto PollSignaling() -> void;

        // DirectLan 直连视频桥接（DirectVideoBridge.cpp）
#ifdef _WIN32
        auto AttachDirectSender(VideoCodec Codec, bool Nvenc) -> void;
        auto AttachDirectReceiver(VideoCodec Codec) -> void;
        auto StartDirectBridge() -> void;
        auto StartDirectSenderWorker() -> void;
        auto StartDirectReceiverWorker() -> void;
        auto StopDirectWorker() -> void;
        auto CleanupDirectBridge() -> void;
#endif

        // 本地 MP4 录屏管线（SessionRecorder.cpp）
#ifdef _WIN32
        auto AttachRecorderProbe() -> void;
        auto StopRecordingInternal() -> void;
        auto FeedRecorder(GstBuffer* EncodedBuffer) -> void;
#endif

        // WebRTC 数据通道与输入收发（DataChannelInput.cpp）
        auto AttachDataChannelSignals() -> void;
#ifdef _WIN32
        auto SyncCursorCapture() -> void;
#endif
        auto ApplyInput(Input Event) -> void;
        auto ReceiveInput(GBytes* Message, bool Motion) -> void;
        auto PrepareChannel(GstWebRTCDataChannel* Candidate, bool Local) -> void;
        auto CreateDataChannels() -> void;
        auto CloseDataChannels(GstWebRTCDataChannel*& ClosingChannel,
            GstWebRTCDataChannel*& ClosingMotion) -> void;
        auto CleanupDataChannels(GstWebRTCDataChannel* ClosingChannel,
            GstWebRTCDataChannel* ClosingMotion) -> void;

        media::Options Options;
        GstElement* Pipeline = nullptr;
        GstElement* Rtc = nullptr;
        GstElement* Video = nullptr;
        GstElement* MediaElement = nullptr;
        GstElement* Encoded = nullptr;
        GstElement* Sink = nullptr;
        detail::CapsPtr LastCaps;
        std::string CapsText;
        unsigned CapsWidth = 0;
        unsigned CapsHeight = 0;
        GstPad* RequestPad = nullptr;
        GstElement* Audio = nullptr;
        GstElement* AudioOutput = nullptr;
        GstPad* AudioRequestPad = nullptr;
        std::shared_ptr<detail::PromiseReply> Reply;
        std::shared_ptr<detail::PromiseReply> CloseReply;
        SignalingJob Job = SignalingJob::None;
        bool LocalSet = false;
        bool RequestedKeyframe = false;

        mutable std::mutex Mutex;
        GstWebRTCDataChannel* Channel = nullptr;
        GstWebRTCDataChannel* MotionChannel = nullptr;
        std::atomic<bool> ChannelIsOpen{false};
        std::atomic<bool> MotionIsOpen{false};
        std::mutex InputMutex;
        // Each reliable packet advances the pointer epoch, including ordinary v1 input packets.
        std::uint32_t InputEpoch = 0;
        std::uint32_t MotionSequence = 0;
        std::optional<Input> UnconfirmedPointer;
        std::optional<QueuedMotion> PendingMotion;
        bool InputClosed = false;

        std::atomic<bool> Stopping{false};
        std::atomic<bool> LinkError{false};
        std::atomic_bool DesiredCursorCapture{true};
        detail::FrameProgress Frames;
        std::atomic<std::uint64_t> RtpBytes{0};
        std::atomic<std::uint64_t> AudioBuffers{0};
        std::atomic<Clock::duration::rep> FirstFrameTick{0};
        std::atomic<Clock::duration::rep> CaptureTick{0};
        std::atomic<Clock::duration::rep> KeyframeTick{0};
        std::atomic<Clock::duration::rep> RtpTick{0};
        std::atomic<Clock::duration::rep> DecodeTick{0};
        detail::FrameProgress CaptureFrames;
        std::atomic<std::uint64_t> CodecFrames{0};

        detail::FrameActivity Activity;

        std::uint32_t PendingCaptureSize = 0;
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
        std::unique_ptr<NativeDxgiPresenter> NativePresenter;
        std::unique_ptr<DirectLanTransport> DirectTransport;
        GstElement* DirectAppElement = nullptr;
        void* DirectSampleEvent = nullptr;
        std::jthread DirectWorker;
        std::mutex DirectPeerMutex;
        std::optional<Address> PendingDirectPeer;
        std::atomic<bool> DirectPeerReady{false};
        std::atomic<bool> DirectForceKeyframe{false};
        std::atomic<std::uint64_t> DirectDropped{0};
#else
        detail::GObjectPtr<GstWebRTCRTPTransceiver> ReceiveTransceiver;
        std::binary_semaphore InputChannelClosed{0};
#endif

        std::mutex BitrateMutex;
        std::atomic<unsigned> TargetKbps{0};
        std::atomic<unsigned> DesiredKbps{0};
        std::atomic_bool FullFps{false};
        std::atomic_bool FullBitrate{false};
        bool BitrateInBps = false;
        std::atomic<unsigned> AvailableBps{0};
        std::shared_ptr<detail::NetworkMeasurements> NetworkStats =
            std::make_shared<detail::NetworkMeasurements>();
        std::uint64_t LastSampledLost = 0;
        Clock::time_point NextStats{};

#ifdef _WIN32
        unsigned ReceiveWidthLimit = 0;
        unsigned ReceiveHeightLimit = 0;
        std::uint32_t PendingFrameSize = 0;

        std::mutex RecordMutex;
        GstElement* RecordPipeline = nullptr;
        GstElement* RecordSrc = nullptr;
        std::atomic<bool> RecordingActive{false};
        bool RecordWaitKeyframe = true;
        GstClockTime RecordBasePts = GST_CLOCK_TIME_NONE;
        Clock::time_point RecordLastPli{};
        Clock::time_point RecordStartedAt{};
        std::atomic<unsigned> RecordPliCount{1};
#endif
    };
} // namespace lr::media
