#include <LanRemote/Core/Input.hpp>
#include <LanRemote/Core/Quality.hpp>
#include <LanRemote/Core/Authorization.hpp>
#include <LanRemote/Core/Capabilities.hpp>
#include <LanRemote/Core/Team.hpp>

#include <iostream>

namespace
{
    using namespace lr;

    void Check(bool Ok, const char* Label)
    {
        if (!Ok)
            throw std::runtime_error(Label);
    }

    template <class Callable>
    void Invalid(Callable Call, const char* Label)
    {
        try
        {
            Call();
        }
        catch (const ProtocolError&)
        {
            return;
        }
        throw std::runtime_error(Label);
    }
} // namespace

int main()
try
{
    auto Ip = IPv4::Parse("192.168.18.1");
    Check(Ip && Ip->IsLocalRange() && Ip->Str() == "192.168.18.1", "IPv4 round trip");
    const auto TailscaleIp = IPv4::Parse("100.64.0.1");
    const auto TailscaleHigh = IPv4::Parse("100.127.255.254");
    const auto PublicAfterCgnat = IPv4::Parse("100.128.0.1");
    Check(TailscaleIp && TailscaleIp->IsLocalRange() && !TailscaleIp->IsPublicUnicast(),
        "RFC 6598 CGNAT low bound enables mesh VPN direct UDP without being public unicast");
    Check(TailscaleHigh && TailscaleHigh->IsLocalRange() && !TailscaleHigh->IsPublicUnicast(),
        "RFC 6598 CGNAT high bound enables mesh VPN direct UDP");
    Check(PublicAfterCgnat && !PublicAfterCgnat->IsLocalRange() && PublicAfterCgnat->IsPublicUnicast(),
        "100.128.0.1 remains public unicast");
    Check(Ip->SharesPrefix(*IPv4::Parse("192.168.18.254"), 24) &&
            !Ip->SharesPrefix(*IPv4::Parse("192.168.19.1"), 24),
        "subnet match");
    for (auto Text : {"010.0.0.1", "10.0.0.256", "10.0.0.1.", "10.0.1", "10.0.-1.2", "::1"})
    {
        Check(!IPv4::Parse(Text), "invalid IPv4 accepted");
    }
    Digest Id{}, Token{}, Other{};
    Id[31] = 1;
    Token[20] = 250;
    Other[0] = 1;
    PairCode Code{{*Ip, PairingPort}, Id, Token};
    auto Parsed = PairCode::Parse(Code.Str());
    Check(Parsed && Parsed->Address == Code.Address && Parsed->Fingerprint == Id && Parsed->Token == Token,
        "pairing code round trip");
    Check(!PairCode::Parse(Code.Str() + "0") && !PairCode::Parse("LR0:127.0.0.1:"), "bad pairing code");
    const PairCode HubCode{{*Ip, 443}, Id, Token, Other};
    const auto PublicCode = PairCode::Parse(HubCode.Str());
    Check(PublicCode && PublicCode->HubCertificate == Other && PublicCode->Fingerprint == Id &&
            PublicCode->Token == Token && PublicCode->Address.Port == 443 &&
            !PairCode::Parse(HubCode.Str().substr(0, HubCode.Str().size() - 1)),
        "hub code and service pin");
    const auto JoinCode = "LRH2:192.168.18.1:45443:" + Hex(Other) + ":" + Hex(Token);
    const auto Enrollment = RelayConnectionCode::Parse(" " + JoinCode + "\r\n");
    Check(Enrollment && Enrollment->Service == Address{*Ip, 45443} && Enrollment->Certificate == Other &&
            Enrollment->Invitation == Token,
        "relay code preserves the nonstandard port, pin and invitation");
    const auto Configure = RelayConnectionCode::Parse("LRH1:192.168.18.1:45443:" + Hex(Other));
    Check(Configure && !Configure->Invitation && !RelayConnectionCode::Parse(JoinCode + ":0") &&
            !RelayConnectionCode::Parse("LRH2:192.168.18.1:45443:" + Hex(Other)),
        "legacy relay code preserved; reject incomplete or trailing invite fields");
    PairingWindow Window;
    const auto Now = Clock::now();
    using namespace std::chrono_literals;
    Window.Open(Token, Now + 1s);
    Check(!Window.Consume(Other, Now) && Window.Consume(Token, Now) && !Window.Consume(Token, Now),
        "one-time token");
    Window.Open(Token, Now + 1s);
    Check(!Window.Consume(Token, Now + 1s), "expired token");
    Window.Open(Token, Clock::time_point::max(), true);
    Check(Window.Active(Now) && Window.Reusable() && Window.Consume(Token, Now) &&
            Window.Consume(Token, Now + std::chrono::hours(24 * 365)),
        "permanent reusable pairing window stays active across repeated uses");
    Window.Close();
    Check(!Window.Active(Now) && !Window.Consume(Token, Now), "closed permanent window rejects token");

    auto Payload = MakePairRequest("客厅电脑", Token);
    auto Packet = Encode({Kind::Pair, Payload});
    auto [Type, Length] = DecodeHeader(std::span(Packet).first<HeaderSize>());
    Check(Type == Kind::Pair && Length == Payload.size(), "framing");
    Check(ReadPairRequest(Payload) == std::pair{std::string("客厅电脑"), Token}, "pair request");
    Packet[4] = 1;
    Invalid([&] { DecodeHeader(std::span(Packet).first<HeaderSize>()); }, "oversize header accepted");
    Packet[4] = 0;
    Packet[2] = 2;
    Invalid([&] { DecodeHeader(std::span(Packet).first<HeaderSize>()); }, "unknown version accepted");
    Payload.pop_back();
    Invalid([&] { ReadPairRequest(Payload); }, "truncated request accepted");
    FrameDecoder Decoder;
    auto Framed = Encode({Kind::Ping, ToBytes("one")});
    auto SecondFrame = Encode({Kind::Pong, ToBytes("two")});
    Framed.insert(Framed.end(), SecondFrame.begin(), SecondFrame.end());
    auto First = Decoder.Feed(std::span(Framed).first(3));
    auto Second = Decoder.Feed(std::span(Framed).subspan(3));
    Check(First.empty() && Second.size() == 2 && String(Second[1].Body) == "two", "fragmented framing");
    Payload = MakeConnect({Compatible, Token});
    auto Request = ReadConnect(Payload);
    Check(Request.Quality.Software && Request.Quality.MaxWidth == 1280 && Request.Resume == Token,
        "connect request");
    Payload.push_back(0);
    Invalid([&] { ReadConnect(Payload); }, "trailing data accepted");
    auto High = ReadConnect(MakeConnect({HighBitrate, {}})).Quality;
    Check(High.Fps == 60 && High.Kbps == 45000 &&
            ReadAccepted(MakeAccepted({1920, 1080, 60, High.Kbps, Token, "H.264"})).Kbps == 45000,
        "high bitrate negotiation");
    High.Kbps = MaxVideoKbps + 1;
    Invalid([&] { MakeConnect({High, {}}); }, "bitrate beyond the limit");
    for (const auto& Preset : EightK)
    {
        const auto Wire = MakeConnect({Preset, Token});
        const auto Av1 = ReadConnect(Wire, VideoCodec::Av1);
        Check(Av1.Resume == Token && Av1.Quality.Codec == VideoCodec::Av1 &&
                Av1.Quality.Kbps == Preset.Kbps && Av1.Quality.Fps == Preset.Fps,
            "AV1 request round trip");
        Invalid([&] { ReadConnect(Wire); }, "old request parser accepted an AV1 payload");
        const Accepted Response{7680, 4320, Preset.Fps, Preset.Kbps, Token, "AV1"};
        Check(ReadAccepted(MakeAccepted(Response, VideoCodec::Av1), VideoCodec::Av1).Kbps == Preset.Kbps,
            "AV1 accepted bitrate round trip");
    }
    auto TooFast = EightK.back();
    TooFast.Fps = 240;
    Invalid([&] { MakeConnect({TooFast, {}}); }, "unverified 8K240 request accepted");
    Invalid([&] { MakeAdvancedConnect({TooFast, {}}); }, "advanced 8K240 request accepted");
    const VideoConfig Portrait{1600, 2560, 120, 40000, 65, false, VideoCodec::Av1, 1000000, VideoColor::Hdr10,
        true};
    const auto Advanced = MakeAdvancedConnect({Portrait, Token, MediaRoute::TurnTls, true});
    const auto Decoded = ReadAdvancedConnect(Advanced);
    Check(Decoded.Route == MediaRoute::TurnTls && Decoded.HdrSink && Decoded.Resume == Token &&
            Decoded.Quality.VirtualDisplay && Decoded.Quality.Color == VideoColor::Hdr10 &&
            Decoded.Quality.NetworkKbps == 1000000 && Decoded.Quality.MaxHeight == 2560,
        "advanced quality and route round trip");
    auto Malformed = Advanced;
    Malformed[0] = 2;
    Invalid([&] { ReadAdvancedConnect(Malformed); }, "unknown advanced schema accepted");
    Malformed = Advanced;
    Malformed.pop_back();
    Invalid([&] { ReadAdvancedConnect(Malformed); }, "truncated advanced request accepted");
    auto Excessive = Portrait;
    Excessive.NetworkKbps = MaxNetworkKbps + 1;
    Invalid([&] { MakeAdvancedConnect({Excessive, {}}); }, "network ceiling outside the supported range");
    auto Requested = AutomaticVideo;
    Requested.Kbps = MaxRequestedVideoKbps;
    const auto Uncapped = ReadAdvancedConnect(MakeAdvancedConnect({VideoForWire(Requested), {}})).Quality;
    Check(Requested.Kbps == 1000000 && Uncapped.Kbps == MaxVideoKbps && Uncapped.NetworkKbps == 0,
        "unlimited network preserves the selected target and bounds the wire bitrate");
    Requested.NetworkKbps = 20000;
    Check(VideoForWire(Requested).Kbps == 16000, "explicit cap reserves bandwidth for protocol overhead");
    ++Requested.Kbps;
    Invalid([&] { VideoForWire(Requested); }, "requested bitrate exceeds the 1000 Mbps setting range");
    const auto Negotiated = ReadAdvancedAccepted(
        MakeAdvancedAccepted({1600, 2560, 60, 40000, Token, "AV1", 200000, VideoColor::Sdr, true},
            VideoCodec::Av1),
        VideoCodec::Av1);
    Check(Negotiated.ToneMapped && Negotiated.EncoderLimitKbps == 200000 && Negotiated.Resume == Token,
        "advanced response");
    const auto Workspace = ReadAdvancedConnect(
        MakeAdvancedConnect({HighBitrate, Token, MediaRoute::Lan, false, true, true, true, 9}, true), true);
    Check(Workspace.Clipboard && Workspace.Audio && Workspace.ListDisplays && Workspace.Display == 9 &&
            Workspace.Resume == Token,
        "workspace capabilities and display selection");
    Accepted Screens{1280, 720, 60, 12000, Token, "H.264", MaxVideoKbps, VideoColor::Sdr, false, true, true,
        9, {{8, 3840, 2160, 144, true, true}, {9, 900, 1600, 60, false, false}}};
    const auto Selected =
        ReadAdvancedAccepted(MakeAdvancedAccepted(Screens, VideoCodec::H264, true), VideoCodec::H264, true);
    Check(Selected.Display == 9 && Selected.Displays == Screens.Displays && Selected.Clipboard &&
            Selected.Audio,
        "workspace display modes and response flags");
    Screens.Displays.push_back(Screens.Displays.front());
    Invalid([&] { MakeAdvancedAccepted(Screens, VideoCodec::H264, true); }, "duplicate display ID accepted");
    Invalid([&]
        { MakeAdvancedConnect({HighBitrate, {}, MediaRoute::Lan, false, false, false, false, 9}, true); },
        "display selection without capability accepted");
    Check(AdaptiveTargetKbps(40000, 10000000, 50000) == 8000 &&
            AdaptiveTargetKbps(8000, 1000000000, 50000) == 9000 &&
            AdaptiveTargetKbps(49500, 1000000000, 50000) == 50000 &&
            AdaptiveTargetKbps(3000, 0, 50000) == 3000,
        "congestion rate cuts, gradual increase and limits");
    const auto Fit = FitQuality(AutomaticVideo, 1365, 768);
    Check(Fit.MaxWidth == 1364 && Fit.MaxHeight == 766, "viewport recommendation aligns chroma dimensions");
    {
        const auto Source = ReadSourceCapabilities(MakeSourceCapabilities({2560, 1600, 144, true}));
        const auto Exact = InitialSourceQuality(AutomaticVideo, Source, VideoCodec::Av1, true);
        const auto Limited = InitialSourceQuality(AutomaticVideo, Source, VideoCodec::H264, true);
        const auto NativeH264 = InitialSourceQuality(AutomaticVideo, Source, VideoCodec::H264, true, true);
        const auto PortraitSource =
            InitialSourceQuality(AutomaticVideo, {1800, 2880, 50, true}, VideoCodec::Av1, false);
        Check(Source.Av1 && Exact.MaxWidth == 2560 && Exact.MaxHeight == 1600 && Exact.Fps == 60 &&
                Exact.Kbps > Limited.Kbps && Limited.MaxWidth == 1728 && Limited.MaxHeight == 1080 &&
                NativeH264.MaxWidth == 2560 && NativeH264.MaxHeight == 1600 &&
                NativeH264.Codec == VideoCodec::H264 && PortraitSource.MaxWidth == 1800 &&
                PortraitSource.MaxHeight == 2880 && PortraitSource.Fps == 50,
            "startup uses native source geometry and a valid scaled fallback");
    }
    {
        AdaptiveQuality Quality(AutomaticVideo, AutomaticQuality);
        const QualitySample Low{2000, 55, 0, true};
        for (int Tick = 0; Tick < 30; ++Tick)
        {
            Check(!Quality.Sample(Low, Now + std::chrono::seconds(Tick)),
                "a lower bandwidth estimate alone must not reduce the source preset's frame rate");
        }
        const QualitySample Drops{2000, 45, 10, true};
        Check(!Quality.Sample(Drops, Now + 30s) && !Quality.Sample(Drops, Now + 31s),
            "brief presentation pressure should not reduce frame rate");
        const auto Drop = Quality.Sample(Drops, Now + 32s);
        Check(Drop && Drop->Video.MaxWidth == AutomaticVideo.MaxWidth && Drop->Video.Fps == 45 &&
                Drop->Reason == QualityChange::Presentation,
            "the source preset should lower frame rate during sustained drops");
    }
    {
        AdaptiveQuality Quality(AutomaticVideo, {VideoSizeMode::Viewport, true, true, true});
        const QualitySample Low{2000, 55, 0, true};
        Check(!Quality.Sample(Low, Now) && !Quality.Sample(Low, Now + 1s),
            "brief congestion changes the profile");
        const auto Drop = Quality.Sample(Low, Now + 2s);
        Check(Drop && Drop->Video.Fps == 45 && Drop->Video.MaxWidth == 1920 &&
                Drop->Reason == QualityChange::Bandwidth,
            "sustained pressure should lower frame rate first");
        for (int Tick = 3; Tick <= 6; ++Tick)
            Quality.Sample(Low, Now + std::chrono::seconds(Tick));
        std::optional<QualityChange> Smaller;
        for (int Tick = 7; Tick <= 10; ++Tick)
            if (auto Change = Quality.Sample(Low, Now + std::chrono::seconds(Tick)))
                Smaller = Change;
        Check(Smaller && Smaller->Video.Fps == 30 && Smaller->Video.MaxWidth == 1280,
            "sustained pressure should lower size after reaching 30 fps");
        const QualitySample Idle{2000, 0, 0, false};
        for (int Tick = 11; Tick < 31; ++Tick)
            Check(!Quality.Sample(Idle, Now + std::chrono::seconds(Tick)),
                "a static source should not downgrade");
        const QualitySample Healthy{50000, 60, 0, true};
        for (int Tick = 31; Tick < 51; ++Tick)
            Check(!Quality.Sample(Healthy, Now + std::chrono::seconds(Tick)),
                "upgrade before a stable interval");
        const auto Restored = Quality.Sample(Healthy, Now + 51s);
        Check(Restored && Restored->Video.MaxWidth == 1920 && Restored->Video.Fps == 30 &&
                Restored->Reason == QualityChange::Restored,
            "restore quality by one step");
    }
    for (const auto* Address : {"127.0.0.1", "169.254.169.254", "100.64.0.1", "198.19.1.9", "192.0.2.1",
             "239.0.0.1", "255.255.255.255"})
    {
        Check(!IPv4::Parse(Address)->IsPublicUnicast(), "special use IPv4 admitted to Internet ICE");
    }
    Check(IPv4::Parse("1.1.1.1")->IsPublicUnicast(), "unicast IPv4 rejected for Internet ICE");

    const Peer LocalPeer{Id, "Windows PC", {*Ip, ControlPort}, true};
    auto Record = EncodePeers(std::array{LocalPeer});
    auto Peers = DecodePeers(Record);
    Check(Peers.size() == 1 && Peers.front().Direct && Peers.front().Address == LocalPeer.Address,
        "trust record");
    const Peer HubPeer{Other, "Remote PC", {*Ip, ControlPort}, false, Token};
    const auto Hybrid = EncodePeers(std::array{LocalPeer, HubPeer});
    const auto Restored = DecodePeers(Hybrid);
    Check(Record.front() == 1 && Hybrid.front() == 2 && Restored.size() == 2 && !Restored[0].HubCertificate &&
            Restored[1].HubCertificate == Token && Restored[0].Direct,
        "legacy and routed device trust");
    Invalid([&] { DecodePeers(EncodePeers(std::array{LocalPeer, LocalPeer})); },
        "duplicate identities accepted");
    Check(CleanName("a\r\n\xE2\x80\xAE"
                    "b") == "ab",
        "untrusted names");
    Check(CanTransition(Phase::Disconnected, Phase::Authenticating) &&
            !CanTransition(Phase::Disconnected, Phase::Streaming) &&
            CanTransition(Phase::Streaming, Phase::Reconnecting) &&
            CanTransition(Phase::Reconnecting, Phase::Authenticating),
        "session progression");
    TrustRegistry Trusted;
    PairingAuthority Authority;
    Authority.Open(Token, Now + 1s);
    Check(Authority.Approve(Token, Id, "主控", {*Ip, ControlPort}, Now, Trusted) &&
            !Authority.Approve(Token, Other, "其他", {*Ip, ControlPort}, Now, Trusted),
        "pairing approval");
    SessionAuthorization Authorization;
    Check(Authorization.Allow(Id, Trusted), "trusted authorization");
    Authorization.Revoke(Id);
    Check(!Authorization.Allow(Id, Trusted), "revocation authorization");
    SessionStateMachine Session;
    auto Generation = Session.Generation();
    Check(Session.Transition(Phase::Authenticating) && Session.Transition(Phase::Negotiating) &&
            Session.Transition(Phase::Streaming) && Session.Accepts(Generation),
        "session state");
    Session.Restart();
    Check(!Session.Accepts(Generation) && Session.Accepts(Session.Generation()), "stale session callback");

    auto Video = FitVideo({10, 10, 800, 800}, 1920, 1080);
    Check(Video.Y == 185 && Video.Width == 800 && Video.Height == 450 && !Video.Map(20, 184), "letterbox");
    Check(Video.Map(10, 185) == std::array<std::uint16_t, 2>{0, 0} &&
            Video.Map(809, 634) == std::array<std::uint16_t, 2>{65535, 65535},
        "pixel endpoints");
    Check(Video.MapClamped(-20, 700) == std::array<std::uint16_t, 2>{0, 65535} && !Rect{}.MapClamped(0, 0),
        "drag across letterbox clamps to the video edge");
    InputOrder OrderedInput;
    std::vector<Input> Emitted;
    const auto Emit = [&](Input Value) { Emitted.push_back(Value); };
    OrderedInput.UpdatePosition(100, 200);
    OrderedInput.UpdatePosition(120, 220);
    OrderedInput.Now({InputKind::Button, 1, 1}, Emit);
    OrderedInput.UpdatePosition(200, 200);
    OrderedInput.Now({InputKind::Release}, Emit);
    Check(Emitted.size() == 3 && Emitted[0].A == 120 && Emitted[1].Kind == InputKind::Button &&
            Emitted[2].Kind == InputKind::Release,
        "ordered input coalescing");
    Check(!DecodeInput(EncodeInput({InputKind::Key, 200, 3})), "invalid scan code");
    Check(DecodeInput(EncodeInput({InputKind::Key, 15, 3})).has_value(), "extended key event");
    Check(DecodeInput(EncodeInput({InputKind::RelativeMove, static_cast<std::uint16_t>(-10), 20}))
                .has_value() &&
            !DecodeInput(EncodeInput({InputKind::RelativeMove, 4097, 0})),
        "bounded relative pointer event");
    Input Pending{InputKind::Move, 100, 200};
    Check(MergePointerMove(Pending, {InputKind::Move, 140, 210}) && Pending.A == 140 && Pending.B == 210 &&
            !MergePointerMove(Pending, {InputKind::Button, 1, 1}),
        "latest absolute move stays ahead of the click");
    Pending = {InputKind::RelativeMove, 20, static_cast<std::uint16_t>(-130)};
    Check(MergePointerMove(Pending, {InputKind::RelativeMove, 5, static_cast<std::uint16_t>(-50)}) &&
            Pending.A == 25 && static_cast<std::int16_t>(Pending.B) == -180 &&
            !MergePointerMove(Pending, {InputKind::RelativeMove, static_cast<std::uint16_t>(-5), 0}) &&
            !MergePointerMove(Pending, {InputKind::RelativeMove, 4090, 0}),
        "relative coalescing preserves direction and wire limits");
    Check(DecodeInput(EncodeInput({InputKind::CaptureCursor, 0})).has_value() &&
            DecodeInput(EncodeInput({InputKind::CaptureCursor, 1})).has_value() &&
            !DecodeInput(EncodeInput({InputKind::CaptureCursor, 2})) &&
            !DecodeInput(EncodeInput({InputKind::CaptureCursor, 0, 1})),
        "capture cursor event accepts a single boolean");
    TouchGesture Touch;
    const auto FirstTouch = Clock::now();
    const auto Gesture = [&](unsigned Id, TouchPhase Phase, int X, int Y, int Elapsed, bool Trackpad = false)
    {
        return Touch.Update({Id, Phase, X, Y, FirstTouch + std::chrono::milliseconds(Elapsed)}, Video, 144,
            Trackpad);
    };
    Check(!Gesture(1, TouchPhase::Down, 40, 50, 0).Count && !Touch.Active(), "touch letterbox ignored");
    Gesture(1, TouchPhase::Down, 100, 200, 10);
    const auto Tap = Gesture(1, TouchPhase::Up, 100, 200, 80);
    Check(Tap.Count == 3 && Tap.Values[0].Kind == InputKind::Move && Tap.Values[1].A == 1 &&
            Tap.Values[1].B == 1 && Tap.Values[2].B == 0,
        "direct touch click order");
    Gesture(2, TouchPhase::Down, 100, 200, 100);
    const auto Drag = Gesture(2, TouchPhase::Move, 140, 210, 150);
    Check(Drag.Count == 3 && Drag.Values[1].Kind == InputKind::Button && Drag.Values[1].B &&
            Gesture(2, TouchPhase::Up, 140, 210, 200).Values[1].B == 0,
        "direct touch drag order");
    Gesture(1, TouchPhase::Down, 100, 250, 300, true);
    const auto Motion = Gesture(1, TouchPhase::Move, 115, 235, 350, true);
    Check(Motion.Count == 1 && Motion.Values[0].Kind == InputKind::RelativeMove && Motion.Values[0].A == 10 &&
            static_cast<std::int16_t>(Motion.Values[0].B) == -10,
        "trackpad DPI relative motion");
    Gesture(2, TouchPhase::Down, 140, 250, 360, true);
    const auto Scroll = Gesture(2, TouchPhase::Move, 140, 130, 400, true);
    Check(Scroll.Count == 1 && Scroll.Values[0].Kind == InputKind::Wheel &&
            static_cast<std::int16_t>(Scroll.Values[0].A) == -120,
        "two finger scroll");
    Touch.Reset();
    Check(!Gesture(2, TouchPhase::Up, 140, 230, 500, true).Count, "interrupted touch has no late click");
    Gesture(3, TouchPhase::Down, 120, 250, 600, true);
    const auto LongPress = Gesture(3, TouchPhase::Up, 120, 250, 1200, true);
    Check(LongPress.Count == 2 && LongPress.Values[0].A == 2, "touchpad right click");
    Gesture(1, TouchPhase::Down, 100, 200, 1300);
    const auto EndOnlyDrag = Gesture(1, TouchPhase::Up, 40, 820, 1350);
    Check(EndOnlyDrag.Count == 4 && EndOnlyDrag.Values[0].Kind == InputKind::Move &&
            EndOnlyDrag.Values[1].Kind == InputKind::Button && EndOnlyDrag.Values[1].A == 1 &&
            EndOnlyDrag.Values[1].B == 1 && EndOnlyDrag.Values[2].Kind == InputKind::Move &&
            EndOnlyDrag.Values[2].B == 65535 && EndOnlyDrag.Values[3].Kind == InputKind::Button &&
            EndOnlyDrag.Values[3].B == 0,
        "coalesced touch drag uses the final sample before releasing");
    Gesture(1, TouchPhase::Down, 100, 250, 1400, true);
    Gesture(2, TouchPhase::Down, 140, 250, 1415, true);
    Gesture(1, TouchPhase::Up, 100, 250, 1430, true);
    Gesture(2, TouchPhase::Move, 165, 250, 1440, true);
    Check(!Gesture(2, TouchPhase::Up, 165, 250, 1450, true).Count,
        "moving the remaining finger never becomes a right click");
    Gesture(1, TouchPhase::Down, 100, 250, 1500);
    Gesture(2, TouchPhase::Down, 140, 250, 1520);
    const auto DirectScroll = Gesture(2, TouchPhase::Move, 140, 370, 1570);
    Check(DirectScroll.Count == 2 && DirectScroll.Values[0].Kind == InputKind::Move &&
            DirectScroll.Values[1].Kind == InputKind::Wheel,
        "direct touch scroll positions the hidden cursor first");
    for (auto NewKind : {Kind::AccountLanAuth, Kind::ClipboardPoll, Kind::ClipboardMeta,
             Kind::ClipboardAck, Kind::ClipboardChunk, Kind::ClipboardCommit,
             Kind::PrivacyControl, Kind::PrivacyReply, Kind::PreviewSnapshotReq, Kind::PreviewSnapshotData,
             Kind::DevPreviewOpen, Kind::DevPreviewData, Kind::DevPreviewClose,
             Kind::TerminalList, Kind::TerminalListReply,
             Kind::GameLibraryReq, Kind::GameLibraryReply, Kind::FileResumeOffer,
             Kind::HostInfoReq, Kind::HostInfoReply, Kind::SelectDisplay,
             Kind::FastInputOffer, Kind::FastInputReady, Kind::AccessAuth, Kind::AccessAuthReply,
             Kind::VoiceUplink, Kind::DisplayStreamRate, Kind::StreamPerfControl})
    {
        const auto NewPacket = Encode({NewKind, ToBytes("ok")});
        const auto [DecodedKind, DecodedSize] = DecodeHeader(std::span(NewPacket).first<HeaderSize>());
        Check(DecodedKind == NewKind && DecodedSize == 2, "extended protocol framing");
    }

    // G03: Gamepad input validation
    const auto PadPacket = EncodeInput({InputKind::Gamepad, static_cast<std::uint16_t>((2u << 8) | 1u), 32000});
    const auto DecodedPad = DecodeInput(PadPacket);
    Check(DecodedPad.has_value() && DecodedPad->Kind == InputKind::Gamepad &&
            DecodedPad->A == static_cast<std::uint16_t>((2u << 8) | 1u) && DecodedPad->B == 32000,
        "valid gamepad event round-trip");
    Check(!DecodeInput(EncodeInput({InputKind::Gamepad, static_cast<std::uint16_t>((4u << 8) | 0u), 0})).has_value(),
        "gamepad rejects slot >= 4");
    Check(!DecodeInput(EncodeInput({InputKind::Gamepad, static_cast<std::uint16_t>((0u << 8) | 7u), 0})).has_value(),
        "gamepad rejects channel >= 7");

    // C04/C08: Capability negotiation & graceful degradation hints
    const CapabilityFlag LocalCaps = CapabilityFlag::DesktopControl | CapabilityFlag::Terminal |
        CapabilityFlag::PrivacyScreen | CapabilityFlag::Gamepad;
    const CapabilityFlag RemoteCaps = CapabilityFlag::DesktopControl | CapabilityFlag::Terminal;
    const auto NegotiatedCaps = NegotiateCapabilities(LocalCaps, RemoteCaps);
    Check(HasCapability(NegotiatedCaps, CapabilityFlag::DesktopControl) &&
            HasCapability(NegotiatedCaps, CapabilityFlag::Terminal) &&
            !HasCapability(NegotiatedCaps, CapabilityFlag::PrivacyScreen) &&
            !MissingCapabilityHint(CapabilityFlag::PrivacyScreen).empty(),
        "capability intersection and missing-capability hint");

    // W06: TeamDirectory RBAC, instant member revocation, and per-device audit trail
    const auto MakeHostId = [](std::uint8_t Tag) -> Digest
    {
        Digest Id{};
        Id.back() = Tag;
        return Id;
    };
    const auto HostA = MakeHostId(1);
    const auto HostB = MakeHostId(2);
    const auto HostOther = MakeHostId(3);

    TeamDirectory Team;
    Team.UpsertMember({"viewer-1", "Alice", TeamRole::Viewer, {"dev-group"}, false});
    Team.UpsertMember({"op-1", "Bob", TeamRole::Operator, {"dev-group"}, false});
    Team.UpsertMember({"admin-1", "Carol", TeamRole::Admin, {"dev-group"}, false});
    Team.AssignDevice({HostA, "dev-group", "Alice", "Lab"});
    Team.AssignDevice({HostB, "dev-group", "Bob", "Lab"});
    Team.AssignDevice({HostOther, "prod-group", "Carol", "DC"});

    Check(Team.Authorize("viewer-1", HostA, TeamAction::PreviewWall, 1700000010), "viewer can view screen");
    Check(!Team.Authorize("viewer-1", HostA, TeamAction::DesktopControl, 1700000011),
        "viewer blocked from desktop control");
    Check(!Team.Authorize("viewer-1", HostA, TeamAction::BatchJob, 1700000012), "viewer blocked from batch job");
    Check(Team.Authorize("op-1", HostA, TeamAction::DesktopControl, 1700000013) &&
            Team.Authorize("op-1", HostA, TeamAction::Terminal, 1700000014) &&
            Team.Authorize("op-1", HostA, TeamAction::FileTransfer, 1700000015) &&
            !Team.Authorize("op-1", HostOther, TeamAction::DesktopControl, 1700000016) &&
            !Team.Authorize("op-1", HostA, TeamAction::BatchJob, 1700000017),
        "operator scoped to assigned device group");
    Check(Team.Authorize("admin-1", HostOther, TeamAction::BatchJob, 1700000018) &&
            Team.Authorize("admin-1", HostA, TeamAction::ManageTeam, 1700000019),
        "admin can run batch jobs and manage members");

    const auto Affected = Team.RevokeMember("op-1", "admin-1", 1700000100);
    Check(Affected.size() == 2 && !Team.Authorize("op-1", HostA, TeamAction::ViewOnly, 1700000101),
        "revoked member loses access immediately and reports affected hosts");
    Check(!Team.AuditForDevice(HostA).empty(), "per-device audit log traceable");

    // W04: BatchJobEngine frozen target set & RetryFailedOnly never re-runs succeeded hosts
    BatchJobEngine Batch;
    std::vector<std::pair<Digest, std::string>> TenHosts;
    for (std::uint8_t I = 1; I <= 10; ++I)
        TenHosts.emplace_back(MakeHostId(I), "Host-" + std::to_string(I));
    const auto JobId = Batch.CreateJob("admin-1", "health-check", "check disk", TenHosts, 3);
    Check(Batch.ClaimNextBatch(JobId).size() == 3, "bounded concurrency claims 3");
    // 6 succeeded, 2 offline, 1 declined, 1 failed
    for (std::uint8_t I = 1; I <= 6; ++I)
        Check(Batch.ReportOutcome(JobId, MakeHostId(I), BatchDeviceStatus::Succeeded, "ok"), "mark ok");
    Check(Batch.ReportOutcome(JobId, MakeHostId(7), BatchDeviceStatus::Offline, "offline"), "mark offline 1");
    Check(Batch.ReportOutcome(JobId, MakeHostId(8), BatchDeviceStatus::Offline, "offline"), "mark offline 2");
    Check(Batch.ReportOutcome(JobId, MakeHostId(9), BatchDeviceStatus::Declined, "declined"), "mark declined");
    Check(Batch.ReportOutcome(JobId, MakeHostId(10), BatchDeviceStatus::Failed, "exit 1"), "mark failed");

    const auto RetriedCount = Batch.RetryFailedOnly(JobId);
    Check(RetriedCount == 4, "retry re-queues exactly 4 non-succeeded hosts");
    const auto* JobAfterRetry = Batch.FindJob(JobId);
    Check(JobAfterRetry != nullptr, "job snapshot exists");
    for (std::size_t I = 0; I < 6; ++I)
    {
        Check(JobAfterRetry->Receipts[I].Status == BatchDeviceStatus::Succeeded,
            "retry never re-executes succeeded hosts");
    }
    const auto Cancelled = Batch.CancelJobsForActor("admin-1");
    Check(Cancelled >= 1, "revoking actor cancels active batch jobs");

    // 顶配虚拟屏控制协议往返校验：8K@240Hz 创建、兼容 1 字节旧式 Remove 及 3 字节精准 TargetId Remove。
    {
        const auto Create8k = ReadDisplayCommand(MakeDisplayCommand({DisplayAction::Create, 7680, 4320, 240, 0}));
        Check(Create8k.Action == DisplayAction::Create && Create8k.Width == 7680 &&
                Create8k.Height == 4320 && Create8k.Refresh == 240 && Create8k.TargetId == 0,
            "8K@240Hz virtual display command roundtrip");
        const auto LegacyRemoveBytes = MakeDisplayCommand({DisplayAction::Remove, 0, 0, 0, 0});
        Check(LegacyRemoveBytes.size() == 1, "legacy remove command stays 1 byte");
        const auto LegacyRemove = ReadDisplayCommand(LegacyRemoveBytes);
        Check(LegacyRemove.Action == DisplayAction::Remove && LegacyRemove.TargetId == 0,
            "legacy remove command roundtrip");
        const auto TargetedRemoveBytes = MakeDisplayCommand({DisplayAction::Remove, 0, 0, 0, 7});
        Check(TargetedRemoveBytes.size() == 3, "targeted remove command encodes 2-byte display ID");
        const auto TargetedRemove = ReadDisplayCommand(TargetedRemoveBytes);
        Check(TargetedRemove.Action == DisplayAction::Remove && TargetedRemove.TargetId == 7,
            "targeted remove command roundtrip");
        bool RejectedBadCreate = false;
        try
        {
            (void)MakeDisplayCommand({DisplayAction::Create, 1920, 1080, 60, 2});
        }
        catch (const ProtocolError&)
        {
            RejectedBadCreate = true;
        }
        Check(RejectedBadCreate, "create command rejects non-zero target ID");
    }

    std::cout << "Core framing, pairing, trust, capabilities, team RBAC, batch jobs and input geometry passed\n";
    return 0;
}
catch (const std::exception& Failure)
{
    std::cerr << Failure.what() << '\n';
    return 1;
}
