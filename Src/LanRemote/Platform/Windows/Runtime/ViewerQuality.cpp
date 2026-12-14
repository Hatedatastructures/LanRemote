#include "Runtime/State.hpp"

#include <LanRemote/Platform/Windows/Display.hpp>

#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace lr::windows
{
    auto DesktopService::State::LowerViewerQuality(runtime::ViewerLoopState& Loop,
        std::string_view Reason) const
        -> bool
    {
        auto& Current = Loop.ActiveSession;
        if (Loop.Rollback || !Loop.RestoreReason.empty() || !Options.AdaptiveFallback ||
            Current->Stopped || Loop.Quality.Software)
        {
            return false;
        }
        const bool Advanced = Loop.Quality.VirtualDisplay ||
            Loop.Quality.Codec != VideoCodec::H264 || Loop.Quality.Color != VideoColor::Sdr;
        const auto Budget = Loop.Quality.NetworkKbps;
        const auto Bitrate = Loop.Quality.Kbps;
        const bool NativeH264 = Loop.Quality.Codec == VideoCodec::H264 &&
            std::uint64_t{Loop.Quality.MaxWidth} * Loop.Quality.MaxHeight > 1920u * 1080u;
        if (Loop.FollowSource && Loop.StartupSource && (Advanced || NativeH264))
        {
            auto Source = *Loop.StartupSource;
            Source.Av1 = false;
            Source.NativeH264 = Source.NativeH264 && !NativeH264;
            Loop.Quality = runtime::ResolveSourceQuality(Current->Info.ConfiguredVideo,
                Current->QualityPolicy, Source, Current->Info.LocalQualityPath);
        }
        else
        {
            Loop.Quality = Advanced ? AutomaticVideo : Compatible;
        }
        Loop.Quality.NetworkKbps = Budget;
        Loop.Quality.Kbps = std::min(Loop.Quality.Kbps, Bitrate);
        Current->Info.QualityFallback = Reason;
        if (!Loop.Rebuilding && !Loop.FollowSource)
        {
            Current->Info.ConfiguredVideo = Loop.Quality;
        }
        Loop.Adaptation.reset();
        return true;
    }

    auto DesktopService::State::FinishViewerVideoChange(runtime::ViewerLoopState& Loop,
        bool Success) const
        -> void
    {
        auto& Current = Loop.ActiveSession;
        if (Success && Current->VideoChangeStarted)
        {
            Current->Info.VideoChangeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                Clock::now() - *Current->VideoChangeStarted)
                                              .count();
        }
        Current->VideoChangeStarted.reset();
        Current->Info.VideoTransition.clear();
    }

    auto DesktopService::State::BeginViewerAdaptation(runtime::ViewerLoopState& Loop,
        const VideoConfig& Selected) const
        -> void
    {
        auto& Current = Loop.ActiveSession;
        if (Loop.Adaptation ||
            (!Current->QualityPolicy.AdaptFps && !Current->QualityPolicy.AdaptSize))
        {
            return;
        }
        auto Initial = Loop.Quality;
        Initial.MaxWidth = Selected.MaxWidth;
        Initial.MaxHeight = Selected.MaxHeight;
        Initial.Fps = Selected.Fps;
        Initial.Kbps = std::min(Loop.Quality.Kbps, Selected.Kbps);
        Loop.Adaptation.emplace(Initial, Current->QualityPolicy);
    }

    auto DesktopService::State::ExchangeViewerVideoFormat(runtime::ViewerAttemptContext& Attempt,
        VideoFormat Wanted)
        -> asio::awaitable<std::optional<VideoFormat>>
    {
        Attempt.Endpoint->AllowVideoFormat(Wanted);
        co_await Attempt.Wire->Write(
            Kind::VideoFormat, MakeVideoFormat(Wanted, Attempt.Selected.Codec), runtime::WireWait);
        const auto Reply = co_await Attempt.Wire->Read(runtime::WireWait);
        if (Reply.Kind == Kind::Close)
        {
            throw runtime::PeerClosed{};
        }
        runtime::CheckReject(Reply);
        if (Reply.Kind != Kind::VideoFormatReply)
        {
            throw ProtocolError("expected live video format reply");
        }
        if (Reply.Body.empty())
        {
            co_return std::nullopt;
        }
        const auto Applied = ReadVideoFormat(Reply.Body, Attempt.Selected.Codec);
        if (Applied.Width > Wanted.Width || Applied.Height > Wanted.Height ||
            Applied.Fps > Wanted.Fps || Applied.Kbps > Wanted.Kbps)
        {
            throw ProtocolError("the live video format exceeds the requested settings");
        }
        co_return Applied;
    }

    auto DesktopService::State::ApplyViewerLiveFormat(runtime::ViewerLoopState& Loop,
        runtime::ViewerAttemptContext& Attempt, VideoConfig Next, bool /*AdaptBitrate*/)
        -> asio::awaitable<runtime::LiveFormatResult>
    {
        auto& Current = Loop.ActiveSession;
        if (!Attempt.LiveVideo || !runtime::SameVideoPipeline(Loop.Quality, Next))
        {
            co_return runtime::LiveFormatResult::Rejected;
        }
        const VideoFormat Wanted{Next.MaxWidth & ~1u, Next.MaxHeight & ~1u, Next.Fps,
            std::min(VideoForWire(Next).Kbps, Attempt.Accepted.EncoderLimitKbps)};
        const auto Before = Attempt.Endpoint->ReadStats().Frames;
        const auto Reply = co_await ExchangeViewerVideoFormat(Attempt, Wanted);
        if (!Reply)
        {
            co_return runtime::LiveFormatResult::Rejected;
        }
        const auto& Applied = *Reply;
        const auto ConfirmFrame = [&](const VideoFormat& Format,
                                      std::uint64_t Frames) -> asio::awaitable<bool>
        {
            const auto Deadline = Clock::now() + std::chrono::milliseconds(2400);
            while (Attempt.Wire->Open() && !Current->Stopped && Clock::now() < Deadline)
            {
                Attempt.Endpoint->Poll();
                const auto Stats = Attempt.Endpoint->ReadStats();
                if (Stats.Frames > Frames && Stats.Width == Format.Width &&
                    Stats.Height == Format.Height)
                {
                    co_return true;
                }
                co_await runtime::Pause(std::chrono::milliseconds(35));
            }
            co_return false;
        };
        const bool SizeChanged =
            Attempt.Selected.MaxWidth != Applied.Width || Attempt.Selected.MaxHeight != Applied.Height;
        if (SizeChanged && !(co_await ConfirmFrame(Applied, Before)))
        {
            if (!Attempt.Wire->Open() || Current->Stopped)
            {
                throw std::runtime_error("media format change was interrupted");
            }
            const VideoFormat Prior{Attempt.Selected.MaxWidth, Attempt.Selected.MaxHeight,
                Attempt.Selected.Fps, Attempt.Selected.Kbps};
            // A frame left over from the previous format cannot prove that the sender resumed it.
            const auto BeforeRestore = Attempt.Endpoint->ReadStats().Frames;
            const auto Returned = co_await ExchangeViewerVideoFormat(Attempt, Prior);
            if (!Returned || Returned->Width != Prior.Width || Returned->Height != Prior.Height ||
                Returned->Fps != Prior.Fps || Returned->Kbps != Prior.Kbps ||
                !(co_await ConfirmFrame(Prior, BeforeRestore)))
            {
                throw std::runtime_error(runtime::FormatRestoreFailure);
            }
            co_return runtime::LiveFormatResult::Restored;
        }
        Attempt.Selected.MaxWidth = Applied.Width;
        Attempt.Selected.MaxHeight = Applied.Height;
        Attempt.Selected.Fps = Applied.Fps;
        Attempt.Selected.Kbps = Applied.Kbps;
        Loop.Quality = Next;
        Current->Info.Requested = Next;
        Current->Info.TargetFps = Applied.Fps;
        Current->Info.TargetKbps = Applied.Kbps;
        Current->Info.Video = Attempt.Endpoint->ReadStats();
        Attempt.MissingRtpSince.reset();
        co_return runtime::LiveFormatResult::Applied;
    }

    auto DesktopService::State::ProbeViewerVideoFormat(runtime::ViewerLoopState& Loop,
        runtime::ViewerAttemptContext& Attempt, const VideoConfig& Next, bool SamePipeline,
        unsigned DisplayId)
        -> asio::awaitable<std::string>
    {
        auto& Current = Loop.ActiveSession;
        const bool HasHdrOutput = Options.TestHdr ||
            (Loop.Window &&
                ReadDisplayInfo(reinterpret_cast<std::uintptr_t>(MonitorFromWindow(
                                    static_cast<HWND>(Loop.Window), MONITOR_DEFAULTTONEAREST)))
                    .Hdr);
        if (Next.Color == VideoColor::Hdr10 && !HasHdrOutput)
        {
            co_return "主控屏尚未启用 HDR。";
        }
        const auto Target = std::ranges::find(Current->Info.Displays, DisplayId, &DisplayMode::Id);
        if (DisplayId && Target == Current->Info.Displays.end())
        {
            co_return "被控显示器已不可用。";
        }
        const auto Width = DisplayId ? Target->Width : Current->Info.SourceWidth;
        const auto Height = DisplayId ? Target->Height : Current->Info.SourceHeight;
        const auto Refresh = DisplayId ? Target->Refresh : Current->Info.SourceRefresh;
        const auto Candidate = !Next.VirtualDisplay && Width && Height
            ? runtime::FitVideoConfigToSource(Next, Width, Height, Refresh)
            : Next;
        if (!media::SupportsVideoFormat(false, Candidate))
        {
            co_return "主控端不支持这组解码参数。";
        }
        if (DisplayId && !Attempt.KnowsVideoSwitch)
        {
            co_return std::string{};
        }
        if (!Attempt.CanProbeVideo)
        {
            if (SamePipeline && Attempt.LiveVideo && Next.Fps <= 60 &&
                Next.MaxWidth * Next.MaxHeight < 7680u * 4320u)
            {
                co_return std::string{};
            }
            co_return "对端版本无法核对这组画质，请升级两端。";
        }
        const ConnectRequest Probe{VideoForWire(Next), {}, Attempt.Transport, HasHdrOutput, false,
            false, DisplayId != 0, DisplayId};
        co_await Attempt.Wire->Write(
            Kind::VideoProbe, MakeAdvancedConnect(Probe, DisplayId != 0), runtime::WireWait);
        const auto Reply = co_await Attempt.Wire->Read(runtime::WireWait);
        if (Reply.Kind == Kind::Close)
        {
            throw runtime::PeerClosed{};
        }
        runtime::CheckReject(Reply);
        if (Reply.Kind != Kind::VideoProbeReply || Reply.Body.size() > 1)
        {
            throw ProtocolError("invalid video capability response");
        }
        if (Reply.Body.empty())
        {
            co_return std::string{};
        }
        switch (static_cast<Rejection>(Reply.Body.front()))
        {
        case Rejection::Display:
            co_return Next.MaxWidth == 7680 && Next.MaxHeight == 4320
                ? "8K 需要原生 7680 × 4320 显示器及对应刷新率。"
                : "被控显示器的刷新率低于所选帧率。";
        case Rejection::Hdr:
            co_return "被控屏尚未启用 HDR。";
        case Rejection::Codec:
            co_return "被控端不支持这组编码参数。";
        case Rejection::VirtualDisplay:
            co_return "被控端未启用可用的虚拟屏驱动。";
        case Rejection::Monitor:
            co_return "被控显示器已不可用。";
        default:
            throw ProtocolError("invalid video capability rejection");
        }
    }

    auto DesktopService::State::ResolveViewerDisplayQuality(runtime::ViewerLoopState& Loop,
        runtime::ViewerAttemptContext& Attempt, VideoConfig Proposed, QualityPolicy Policy,
        unsigned DisplayId)
        -> asio::awaitable<VideoConfig>
    {
        auto& Current = Loop.ActiveSession;
        auto Fitted = runtime::ViewerQuality(Proposed, Policy, Loop.Window);
        if ((!runtime::UsesSourceProfile(Policy) && !Policy.FollowRefresh) ||
            (Proposed.VirtualDisplay && !Policy.FollowRefresh))
        {
            co_return Fitted;
        }
        SourceCapabilities Source{Current->Info.SourceWidth, Current->Info.SourceHeight,
            Current->Info.SourceRefresh};
        if (DisplayId)
        {
            const auto Target =
                std::ranges::find(Current->Info.Displays, DisplayId, &DisplayMode::Id);
            if (Target == Current->Info.Displays.end())
            {
                co_return Fitted;
            }
            Source = {Target->Width, Target->Height, Target->Refresh};
        }
        if (!runtime::UsesSourceProfile(Policy) || Proposed.Software)
        {
            if (Policy.FollowRefresh)
            {
                const unsigned LocalHz = runtime::LocalMonitorRefresh(Loop.Window);
                Fitted.Fps = std::min(LocalHz,
                    Proposed.Software                        ? 30u
                        : Proposed.Codec == VideoCodec::H264 ? 60u
                                                             : 240u);
            }
            co_return Fitted;
        }
        if (Attempt.Wire->NativeSession())
        {
            co_await Attempt.Wire->Write(Kind::SourceInfo,
                DisplayId ? MakeDisplayId(DisplayId) : Bytes{}, runtime::WireWait);
            const auto Reply = co_await Attempt.Wire->Read(runtime::WireWait);
            if (Reply.Kind == Kind::Close)
            {
                throw runtime::PeerClosed{};
            }
            if (Reply.Kind != Kind::SourceInfoReply)
            {
                throw ProtocolError("unexpected display source reply");
            }
            if (!Reply.Body.empty())
            {
                Source = ReadSourceCapabilities(Reply.Body, true);
            }
        }
        else if (!DisplayId || DisplayId == Current->Info.Display)
        {
            Source.Av1 = Loop.StartupSource && Loop.StartupSource->Av1;
        }
        if (Source.Width < 64 || Source.Height < 64)
        {
            co_return Fitted;
        }
        co_return runtime::ResolveSourceQuality(Proposed, Policy, Source,
            Current->Info.LocalQualityPath, runtime::LocalMonitorRefresh(Loop.Window),
            runtime::LocalLinkSpeedKbps(Attempt.Local));
    }

    auto DesktopService::State::HandleViewerQualityChange(runtime::ViewerLoopState& Loop,
        runtime::ViewerAttemptContext& Attempt, std::pair<VideoConfig, QualityPolicy> Pending,
        bool& RestartVideo)
        -> asio::awaitable<void>
    {
        auto& Current = Loop.ActiveSession;
        const auto& [Proposal, Policy] = Pending;
        const auto Next = co_await ResolveViewerDisplayQuality(Loop, Attempt, Proposal, Policy, 0);
        const bool MatchingPipeline = runtime::SameVideoPipeline(Loop.Quality, Next);
        auto Notice = co_await ProbeViewerVideoFormat(Loop, Attempt, Next, MatchingPipeline);
        if (!Notice.empty())
        {
            Current->Info.QualityFallback = std::move(Notice);
            FinishViewerVideoChange(Loop, false);
        }
        else
        {
            Current->Info.VideoTransition =
                MatchingPipeline ? "正在调整串流画质…" : "正在切换画面…";
            Update();
            Loop.Rollback = runtime::ViewerPreviousVideo{
                Loop.Quality, Current->QualityPolicy, Current->Info.Display};
            bool AppliedLive = false;
            if (MatchingPipeline)
            {
                const auto Result =
                    co_await ApplyViewerLiveFormat(Loop, Attempt, Next, Policy.AdaptBitrate);
                if (Result == runtime::LiveFormatResult::Applied)
                {
                    Loop.Quality = Next;
                    Current->QualityPolicy = Policy;
                    Current->Info.ConfiguredVideo = Proposal;
                    Current->Info.ConfiguredPolicy = Policy;
                    Current->Info.QualityFallback.clear();
                    Current->Info.AutomaticAdjustment.clear();
                    Loop.Adaptation.reset();
                    BeginViewerAdaptation(Loop, Attempt.Selected);
                    FinishViewerVideoChange(Loop, true);
                    Loop.Rollback.reset();
                    AppliedLive = true;
                }
                else if (Result == runtime::LiveFormatResult::Restored)
                {
                    Current->Info.QualityFallback = "未收到所选尺寸的新画面，已恢复上一档。";
                    FinishViewerVideoChange(Loop, false);
                    Loop.Rollback.reset();
                    AppliedLive = true;
                }
            }
            if (!AppliedLive)
            {
                // 热更新帧率/码率被管线拒绝时自动平滑重建媒体流，绝不卡一下直接回退失效。
                Current->Info.VideoTransition = "正在切换画面…";
                Loop.Rebuilding = Pending;
                Loop.Quality = Next;
                Current->QualityPolicy = Policy;
                Current->Info.QualityFallback.clear();
                Current->Info.AutomaticAdjustment.clear();
                Loop.Adaptation.reset();
                RestartVideo = true;
            }
        }
        Update();
    }

    auto DesktopService::State::HandleViewerSelectDisplay(runtime::ViewerLoopState& Loop,
        runtime::ViewerAttemptContext& Attempt, unsigned NextDisplay, bool& RestartVideo)
        -> asio::awaitable<void>
    {
        auto& Current = Loop.ActiveSession;
        // 优先尝试零重连 <20ms 原位热切屏（复用现有 WebRTC 与硬解管线），失败才回退完整重建
        bool HotSwitched = false;
        if (Attempt.Wire->NativeSession() && !Current->Info.SourceHdr)
        {
            // 提前放宽接收端 capsfilter 尺寸范围，确保新显示器首帧 IDR 到达瞬间零丢弃直接出画
            if (const auto TargetDisp =
                    std::ranges::find(Current->Info.Displays, NextDisplay, &DisplayMode::Id);
                TargetDisp != Current->Info.Displays.end() && TargetDisp->Width >= 64 &&
                TargetDisp->Height >= 64)
            {
                Attempt.Endpoint->AllowVideoFormat(
                    {TargetDisp->Width, TargetDisp->Height, Loop.Quality.Fps, Loop.Quality.Kbps});
            }
            co_await Attempt.Wire->Write(
                Kind::SelectDisplay, MakeDisplayId(NextDisplay), runtime::WireWait);
            const auto HotReply = co_await Attempt.Wire->Read(runtime::WireWait);
            if (HotReply.Kind == Kind::Close)
            {
                throw runtime::PeerClosed{};
            }
            if (HotReply.Kind == Kind::SourceInfoReply && !HotReply.Body.empty())
            {
                const auto HotSource = ReadSourceCapabilities(HotReply.Body, true);
                if (HotSource.Width >= 64 && HotSource.Height >= 64)
                {
                    Attempt.Endpoint->AllowVideoFormat(
                        {HotSource.Width, HotSource.Height, Loop.Quality.Fps, Loop.Quality.Kbps});
                    Loop.SelectedDisplay = NextDisplay;
                    Current->Info.Display = NextDisplay;
                    Current->Info.SourceWidth = HotSource.Width;
                    Current->Info.SourceHeight = HotSource.Height;
                    Current->Info.SourceRefresh = HotSource.Refresh;
                    Loop.Quality.MaxWidth = HotSource.Width;
                    Loop.Quality.MaxHeight = HotSource.Height;
                    Current->Info.QualityFallback.clear();
                    FinishViewerVideoChange(Loop, true);
                    HotSwitched = true;
                    Update();
                }
            }
        }
        if (!HotSwitched)
        {
            const auto NextQuality = runtime::UsesSourceProfile(Current->QualityPolicy) ||
                    Current->QualityPolicy.FollowRefresh
                ? co_await ResolveViewerDisplayQuality(
                      Loop, Attempt, Current->Info.ConfiguredVideo, Current->QualityPolicy,
                      NextDisplay)
                : Loop.Quality;
            if (auto Notice =
                    co_await ProbeViewerVideoFormat(Loop, Attempt, NextQuality, false, NextDisplay);
                !Notice.empty())
            {
                Current->Info.QualityFallback = std::move(Notice);
                FinishViewerVideoChange(Loop, false);
                Update();
            }
            else
            {
                if (!Loop.Rollback)
                {
                    Loop.Rollback = runtime::ViewerPreviousVideo{
                        Loop.Quality, Current->QualityPolicy, Current->Info.Display};
                }
                Loop.SelectedDisplay = NextDisplay;
                Loop.Quality = NextQuality;
                Loop.Adaptation.reset();
                Current->Info.VideoTransition = "正在切换显示器…";
                RestartVideo = true;
                Update();
            }
        }
    }

    auto DesktopService::State::HandleViewerAdaptiveSample(runtime::ViewerLoopState& Loop,
        runtime::ViewerAttemptContext& Attempt, const media::Stats& Stats,
        const std::array<std::uint64_t, 6>& Remote, Clock::time_point Now)
        -> asio::awaitable<void>
    {
        auto& Current = Loop.ActiveSession;
        if (Stats.MediaRttMs > 0 && (Attempt.RttFloor < 0 || Stats.MediaRttMs < Attempt.RttFloor))
        {
            Attempt.RttFloor = Stats.MediaRttMs;
        }
        const auto Lost =
            Attempt.Previous.PacketsLost >= 0 && Stats.PacketsLost > Attempt.Previous.PacketsLost
            ? static_cast<std::uint64_t>(Stats.PacketsLost - Attempt.Previous.PacketsLost)
            : 0;
        const auto Packets = Stats.PacketsReceived >= Attempt.Previous.PacketsReceived
            ? Stats.PacketsReceived - Attempt.Previous.PacketsReceived
            : 0;
        const bool LossPressure = Lost >= 3 && Packets >= 12 &&
            static_cast<double>(Lost) > 0.04 * static_cast<double>(Packets);
        const bool LatencyPressure = Attempt.RttFloor > 0 &&
            Stats.MediaRttMs > Attempt.RttFloor + 80 &&
            Stats.MediaRttMs > Attempt.RttFloor * 1.5;
        if (Loop.Adaptation && !Attempt.MainStreamThrottled && !Current->InputRecoverySince &&
            (!Current->Files || !Current->Files->Transferring()))
        {
            const QualitySample Sample{
                Current->Info.AvailableKbps,
                Stats.Frames >= Attempt.Previous.Frames
                    ? Stats.Frames - Attempt.Previous.Frames
                    : 0,
                Stats.Dropped >= Attempt.Previous.Dropped
                    ? Stats.Dropped - Attempt.Previous.Dropped
                    : 0,
                Attempt.PreviousRemote && Remote[0] > (*Attempt.PreviousRemote)[0] &&
                    Remote[1] > (*Attempt.PreviousRemote)[1],
                LossPressure || LatencyPressure,
            };
            if (const auto Change = Loop.Adaptation->Sample(Sample, Now))
            {
                Current->Info.AutomaticAdjustment =
                    Change->Reason == QualityChange::Restored     ? "连接稳定，已逐档恢复画质"
                    : Change->Reason == QualityChange::Presentation
                    ? "呈现负载较高，已降低画质"
                    : "网络波动，已降低画质";
                if ((co_await ApplyViewerLiveFormat(
                        Loop, Attempt, Change->Video, Current->QualityPolicy.AdaptBitrate)) !=
                    runtime::LiveFormatResult::Applied)
                {
                    Loop.Adaptation.reset();
                    Current->Info.AutomaticAdjustment = "已保留当前画面，继续调整码率。";
                }
            }
        }
    }

    auto DesktopService::State::HandleViewerRollback(runtime::ViewerLoopState& Loop,
        runtime::ViewerAttemptContext& Attempt)
        -> void
    {
        auto& Current = Loop.ActiveSession;
        if (Loop.Rollback && !Attempt.SentRestart && !Current->Stopped &&
            !Attempt.AuthorizationLost)
        {
            if (Loop.Window && Attempt.Endpoint && !Current->Info.TransitionStill)
            {
                try
                {
                    Current->Info.TransitionStill = Attempt.Endpoint->CopyVideoStill();
                }
                catch (const std::exception&)
                {
                }
            }
            Loop.Quality = Loop.Rollback->Quality;
            Loop.SelectedDisplay = Loop.Rollback->Display;
            Current->QualityPolicy = Loop.Rollback->Policy;
            Loop.RestoreReason = std::string("已恢复上次可用画面。") +
                (Attempt.PresentationFailed ? "主控端未能呈现新画面。"
                                            : runtime::VideoSwitchFailure(Attempt.VideoFailure));
            Current->Info.VideoTransition = "正在恢复上次可用画面…";
            Loop.Adaptation.reset();
            Loop.Rebuilding.reset();
            Loop.Rollback.reset();
            Attempt.Retry = true;
            Attempt.AdvanceRoute = false;
        }
        else if (!Attempt.SentRestart && !Loop.Rollback && Loop.RestoreReason.empty() &&
            Current->VideoChangeStarted)
        {
            FinishViewerVideoChange(Loop, false);
            Current->Info.QualityFallback = "画质切换中断，正在恢复当前会话。";
        }
    }
} // namespace lr::windows
