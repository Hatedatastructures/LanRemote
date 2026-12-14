#include "Runtime/State.hpp"

#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Platform/Windows/Display.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

namespace lr::windows
{
    auto DesktopService::State::RunMobileDirectHost(const std::shared_ptr<runtime::Session>& Current,
        const std::shared_ptr<ControlChannel>& Wire, IPv4 Local,
        runtime::HostControlSession& ControlSession, runtime::HostCapturePlan& Plan,
        bool PreferHevc, bool ExtendSecondScreen,
        std::unique_ptr<media::MobileDirectHost>& DirectHost, bool& AllowRetry)
        -> asio::awaitable<void>
    {
        auto& Screen = Current->Display;
        auto& Capture = Plan.Capture;
        auto& ScreenMode = ControlSession.ScreenMode;
        DirectHost = std::make_unique<media::MobileDirectHost>(media::MobileDirectOptions{
            Local,
            Screen.Monitor,
            Capture,
            Screen.Hdr,
            Screen.SdrWhiteNits,
            [Permit = Current->Permit](Input Event) { Permit->Handle(Event); },
            PreferHevc,
            Plan.DirectAudio,
            [this, WeakWire = std::weak_ptr<ControlChannel>(Wire)]
            {
                asio::post(Io,
                    [WeakWire]
                    {
                        if (auto Channel = WeakWire.lock())
                        {
                            Channel->Close();
                        }
                    });
            },
            [Current](std::span<const std::uint8_t> VoiceFrame)
            {
                if (!Current->VoiceRouter)
                {
                    Current->VoiceRouter = std::make_unique<VoiceOutputRouter>();
                }
                Current->VoiceRouter->PushEncodedFrame(VoiceFrame);
            },
        });
        const auto Backend = DirectHost->BackendName();
        const auto DirectCodec = DirectHost->CodecName();
        const bool DirectHdrActive = DirectHost->IsHdr10();
        if (!DirectHdrActive && Capture.Color == VideoColor::Hdr10)
        {
            Capture.Color = VideoColor::Sdr;
        }
        const bool DirectToneMapped = Screen.Hdr && !DirectHdrActive;
        // MakeAccepted 的 H.264 码率字段为 uint16（<=50000），高码率真实值通过 DirectOffer JSON 下发。
        const auto WireKbps = std::min(Capture.Kbps, MaxVideoKbps);
        Accepted AcceptedInfo{Capture.MaxWidth, Capture.MaxHeight, Capture.Fps, WireKbps,
            runtime::RandomDigest(), Backend, Plan.EncoderLimit, Capture.Color, DirectToneMapped,
            false, Plan.DirectAudio, 0, {}, false};
        Current->MediaResume = AcceptedInfo.Resume;
        Current->Info.Encoder = Backend;
        Current->Info.TargetKbps = Capture.Kbps;
        Current->Info.TargetFps = AcceptedInfo.Fps;
        Current->Info.EncoderLimitKbps = Plan.EncoderLimit;
        Current->Info.Color = Capture.Color;
        Current->Info.ToneMapped = DirectToneMapped;
        co_await Wire->Write(
            Kind::Accepted, MakeAccepted(AcceptedInfo, Capture.Codec), runtime::WireWait);
        std::string DisplaysJson = "[";
        const auto ActiveList = ActiveDisplays();
        for (std::size_t I = 0; I < ActiveList.size(); ++I)
        {
            if (I > 0)
            {
                DisplaysJson += ",";
            }
            const auto& D = ActiveList[I];
            DisplaysJson += "{\"id\":" + std::to_string(D.Id) +
                ",\"width\":" + std::to_string(D.Bounds.Width) +
                ",\"height\":" + std::to_string(D.Bounds.Height) +
                ",\"refresh\":" + std::to_string(D.Refresh) +
                ",\"primary\":" + (D.Primary ? "true" : "false") +
                ",\"virtual\":" + (D.IsVirtual ? "true" : "false") + "}";
        }
        DisplaysJson += "]";
        const std::string DirectOffer = std::string("{\"native\":true,\"host\":\"") + Local.Str() +
            "\",\"port\":" + std::to_string(DirectHost->Port()) +
            ",\"udpPort\":" + std::to_string(DirectHost->UdpPort()) + ",\"key\":\"" +
            DirectHost->KeyBase64() + "\",\"width\":" + std::to_string(Capture.MaxWidth) +
            ",\"height\":" + std::to_string(Capture.MaxHeight) +
            ",\"fps\":" + std::to_string(Capture.Fps) +
            ",\"kbps\":" + std::to_string(Capture.Kbps) + ",\"codec\":\"" + DirectCodec +
            "\",\"audio\":" + (Plan.DirectAudio ? "true" : "false") +
            ",\"hdr\":" + (DirectHdrActive ? "true" : "false") +
            ",\"hdrSupported\":" + (Plan.PhysicalHostHdr ? "true" : "false") +
            ",\"extendSecondScreen\":" +
            ((ExtendSecondScreen && Plan.VirtualScreen) ? "true" : "false") +
            ",\"activeDisplay\":" + std::to_string(Screen.Id) + ",\"displays\":" + DisplaysJson +
            "}";
        co_await Wire->Write(Kind::Offer, ToBytes(DirectOffer), runtime::WireWait);
        auto Answer = co_await Wire->Read(runtime::SetupWait);
        if (Answer.Kind != Kind::Answer)
        {
            throw ProtocolError("expected native mobile answer");
        }
        Current->Permit->Enable(Screen.Bounds);
        const auto ConnectUntil = Clock::now() + std::chrono::seconds(6);
        while (!DirectHost->Connected() && !DirectHost->Failed() && Wire->Open() &&
            !Current->Stopped && Clock::now() < ConnectUntil)
        {
            co_await runtime::Pause(std::chrono::milliseconds(5));
        }
        if (!DirectHost->Connected() || DirectHost->Failed())
        {
            throw std::runtime_error("native mobile media socket failed to connect");
        }
        MediaResume.reset();
        Current->Ready = true;
        ControlSession.ChangingScreen = 0;
        SetPhase(Current, Phase::Streaming);
        auto Stamp = Clock::now();
        std::uint64_t PrevFrames = 0;
        std::uint64_t PrevBytes = 0;
        while (Wire->Open() && !Closing && !Current->Stopped && !DirectHost->Failed())
        {
            auto Control = co_await Wire->Read(runtime::WireWait);
            if (Current->Stopped || DirectHost->Failed())
            {
                break;
            }
            if (Control.Kind == Kind::Close && Control.Body.empty())
            {
                AllowRetry = false;
                break;
            }
            if (Current->SecureDesktop)
            {
                (void)runtime::RefreshCaptureDisplay(Screen, Options.TestHdr);
            }
            else if (!UserDesktopActive())
            {
                if (!Current->Info.InputCovered)
                {
                    Current->Permit->Disable();
                    Current->Info.InputCovered = true;
                    Status = "被控端正在显示 UAC 安全桌面或锁屏（安装服务版后可直接操作）";
                    Update();
                }
            }
            else
            {
                if (Current->Info.InputCovered)
                {
                    Current->Info.InputCovered = false;
                    Current->Permit->Enable(Screen.Bounds);
                    Status.clear();
                    Update();
                }
                (void)runtime::RefreshCaptureDisplay(Screen, Options.TestHdr);
            }
            if (Control.Kind == Kind::PrivacyControl && Control.Body.size() == 1)
            {
                const bool EnablePrivacy = (Control.Body[0] & 0x01u) != 0;
                const bool LockOnDisconnect = (Control.Body[0] & 0x02u) != 0;
                const auto PrivacyResult = Privacy_.Apply(EnablePrivacy, LockOnDisconnect);
                Bytes Reply{static_cast<std::uint8_t>(PrivacyResult.BlankDisplayActive ? 1 : 0),
                    static_cast<std::uint8_t>(PrivacyResult.LockOnDisconnect ? 1 : 0)};
                co_await Wire->Write(Kind::PrivacyReply, std::move(Reply), runtime::WireWait);
                continue;
            }
            if (Control.Kind == Kind::SelectDisplay && Control.Body.size() == 2)
            {
                const auto WantedId = ReadDisplayId(Control.Body);
                const auto List = ActiveDisplays();
                const auto Match = std::ranges::find(List, WantedId, &DisplayInfo::Id);
                if (Match != List.end() && Match->Monitor != 0 && Match->Bounds.Width >= 64 &&
                    Match->Bounds.Height >= 64)
                {
                    Screen = *Match;
                    const unsigned NewW = static_cast<unsigned>(Screen.Bounds.Width) & ~1u;
                    const unsigned NewH = static_cast<unsigned>(Screen.Bounds.Height) & ~1u;
                    Capture.MaxWidth = NewW;
                    Capture.MaxHeight = NewH;
                    Current->Info.Display = Screen.Id;
                    Current->Info.SourceWidth = NewW;
                    Current->Info.SourceHeight = NewH;
                    Current->Info.SourceRefresh = Screen.Refresh;
                    Current->Permit->Enable(Screen.Bounds);
                    DirectHost->SwitchMonitor(Screen.Monitor, NewW, NewH, Screen.Id);
                    Update();
                }
                continue;
            }
            if (Control.Kind == Kind::ScreenScaleGet || Control.Kind == Kind::ScreenScaleSet)
            {
                Bytes ScaleReply;
                if (Options.AllowScreenScaling &&
                    Current->Info.Origin != ConnectionOrigin::Assistance)
                {
                    const bool Applied = Control.Kind == Kind::ScreenScaleGet
                        ? Control.Body.empty()
                        : ScreenMode.Scale(Screen, ReadDisplayId(Control.Body));
                    if (Applied)
                    {
                        if (const auto Scales = ScreenMode.Scales(Screen))
                        {
                            ScaleReply = MakeScreenScales(*Scales);
                        }
                        Current->Info.ScreenModeChanged = ScreenMode.Changed();
                    }
                }
                co_await Wire->Write(
                    Kind::ScreenScaleReply, std::move(ScaleReply), runtime::WireWait);
                continue;
            }
            if (Control.Kind == Kind::Ping && Control.Body.empty())
            {
                const auto Now = Clock::now();
                const auto Elapsed = std::chrono::duration<double>(Now - Stamp).count();
                const auto CurFrames = DirectHost->Frames();
                const auto CurBytes = DirectHost->BytesSent();
                if (Elapsed >= 1.0)
                {
                    Current->Info.Video.Width = Capture.MaxWidth;
                    Current->Info.Video.Height = Capture.MaxHeight;
                    Current->Info.Video.Frames = CurFrames;
                    Current->Info.SendFps = static_cast<double>(CurFrames - PrevFrames) / Elapsed;
                    Current->Info.BitrateKbps =
                        static_cast<double>(CurBytes - PrevBytes) / Elapsed * 0.008;
                    const auto InputState = Current->Permit->ReadStatus();
                    Current->Info.InputBlocked = InputState.Blocked;
                    Current->Info.InputCovered = InputState.Covered;
                    Current->Info.InputPaused = InputState.Paused;
                    Current->Info.InputIntegrityBlocked = InputState.IntegrityBlocked;
                    Current->Info.ManagedReceiverInput = Options.ManagedReceiver;
                    Current->Info.InputMoves = InputState.Moves;
                    Current->Info.InputButtons = InputState.Buttons;
                    PrevFrames = CurFrames;
                    PrevBytes = CurBytes;
                    Stamp = Now;
                    Update();
                }
                Bytes Pong(16, 0);
                co_await Wire->Write(Kind::Pong, std::move(Pong), runtime::WireWait);
                continue;
            }
        }
        Current->Permit->Disable();
        Privacy_.EndSession();
        AllowRetry = false;
    }
} // namespace lr::windows
