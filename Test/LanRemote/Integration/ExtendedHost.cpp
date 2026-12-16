#include "DevPreviewHost.hpp"
#include "GameLibrary.hpp"
#include "GamepadHost.hpp"
#include "PreviewSnapshot.hpp"
#include "Runtime/DeviceList.hpp"
#include "Runtime/Helpers.hpp"
#include "WakeOnLan.hpp"
#include <LanRemote/PhoneControl/PhoneControl.hpp>
#include <LanRemote/Terminal/TerminalHost.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>

namespace
{
    using namespace lr;
    using namespace lr::windows;

    auto Check(bool Condition, const char* Label) -> void
    {
        if (!Condition)
            throw std::runtime_error(Label);
    }

    /** @brief f3f87b9。手机广播、账户、地址、别名及共享开关在工作区的组合。 */
    auto CheckDeviceRows() -> void
    {
        const Digest Self{1}, Other{2};
        const auto Local = IPv4{0x0a000001};
        const std::array Interfaces{Interface{Local, 24, 1, "local"}};
        const DevicePreferences Saved{{Other, {"alias", true, 31}}};
        DesktopState State;
        State.Account.LanTag.emplace();
        for (unsigned Mask = 0; Mask < 1024; ++Mask)
        {
            const bool Phone = Mask & 1;
            const bool HasId = Mask & 2;
            const bool Matching = Mask & 4;
            const bool IsSelf = Mask & 8;
            const bool IsLocal = Mask & 16;
            const bool Share = Mask & 32;
            const bool Direct = Mask & 64;
            const bool Ready = Mask & 128;
            const bool HasPrefs = Mask & 256;
            const bool Android = Mask & 512;
            DiscoveredDevice Device;
            Device.Name = "model";
            Device.MarketName = "phone";
            Device.System = Android ? "Android" : "Windows";
            Device.Address = {IsLocal ? Local : IPv4{0x0a000002}, Phone ? phone::PhoneControlPort : ControlPort};
            if (HasId)
                Device.Fingerprint = IsSelf ? Self : Other;
            if (Matching)
                Device.AccountTag = State.Account.LanTag;
            Device.TrustedLanDirect = Direct;
            Device.LanShare = Share;
            Device.PhoneReady = Ready;
            const bool Identified = HasId && (Matching || Direct || (Phone && Share));
            const bool Visible = !IsLocal && !(HasId && IsSelf) && (!Phone || Identified);
            const auto Rows = runtime::DeviceRows(State, Self, {&Device, 1}, Interfaces,
                HasPrefs ? Saved : DevicePreferences{});
            Check(Rows.size() == (Visible ? 1u : 0u), "unexpected device visibility");
            if (!Visible)
                continue;
            const auto& Row = Rows[0];
            const bool Alias = Identified && HasPrefs;
            Check(Row.PhoneHost == Phone && Row.PhoneReady == (Phone && Ready) &&
                Row.LanShare == (Phone && Share) && Row.TrustedLanDirect == (Identified && Direct) &&
                Row.Account == (HasId && Matching) && Row.AccountOnline == Row.Account && !Row.Trusted &&
                Row.HasAlias == Alias && Row.Pinned == Alias && Row.LastConnected == (Alias ? 31 : 0) &&
                Row.Id == (Identified ? Hex(Other) : Device.Address.Ip.Str()) &&
                Row.Name == (Alias ? "alias" : Phone && Android ? "phone" : "model"),
                "merged device lost its identity or capability");
        }
        const Digest Next{3};
        const Address A{IPv4{0x0a000004}}, B{IPv4{0x0a000005}};
        State.Peers = {{Other, "first", A}, {Next, "second", B}};
        const std::array More{Peer{Next, "ignored", A, true}, Peer{Next, "still ignored", A, false}};
        runtime::MergeReceiverPeers(State.Peers, More);
        Check(State.Peers.size() == 2 && State.Peers[1].Address == B && !State.Peers[1].Direct,
            "receiver overwrote a paired device address");
        const std::array Devices{DiscoveredDevice{"old", "Linux", A, {}, {}},
            DiscoveredDevice{"second", "Windows", A, Next, {}, true},
            DiscoveredDevice{"second", "Windows", B, Next, {}}};
        const auto Rows = runtime::DeviceRows(State, Self, Devices, {}, {});
        Check(Rows.size() == 2 && Rows[0].Id == Hex(Other) && Rows[0].TrustedLanDirect &&
            Rows[0].Address == A && Rows[1].Address == B && !Rows[1].TrustedLanDirect,
            "first matching address or fingerprint changed");
    }

    auto CheckFormatConfirmation()
        -> void
    {
        using namespace std::chrono_literals;
        const VideoFormat Prior{1920, 1080, 60, 12000};
        for (unsigned I = 0; I < 256; ++I)
        {
            const VideoFormat Reply{Prior.Width + (I & 1), Prior.Height + (I & 2),
                Prior.Fps + (I & 4), Prior.Kbps + (I & 8)};
            const auto Ack = (I & 16) ? std::optional<VideoFormat>{} : std::optional{Reply};
            media::FrameSample Stats{};
            Stats.Frames = 99 + ((I >> 5) & 1);
            Stats.Width = Prior.Width - (I & 64);
            Stats.Height = Prior.Height - (I & 128);
            Check((Ack == Prior) == ((I & 31) == 0), "wrong format reply accepted");
            Check(runtime::FreshVideoFrame(Stats, Prior, 99) == ((I & 224) == 32),
                "old or mismatched frame accepted");
        }
        for (int Arrival = 0; Arrival <= 2400; ++Arrival)
        {
            auto Elapsed = 0ms;
            while (Elapsed.count() < Arrival)
            {
                Elapsed += runtime::FormatCheckDelay(Elapsed);
            }
            const int Interval = Arrival <= 105 ? 5 : 35;
            Check(Elapsed.count() == ((Arrival + Interval - 1) / Interval) * Interval,
                "missed format confirmation interval");
        }
    }

    auto CheckSourceLimits()
        -> void
    {
        for (const int Width : {3840, 7679, 7680, 7681})
        {
            for (const int Height : {2160, 4319, 4320, 4321})
            {
                for (const unsigned Hz : {15u, 29u, 30u, 60u, 120u, 240u})
                {
                    for (unsigned Flags = 0; Flags < 4; ++Flags)
                    {
                        const DisplayInfo Screen{0, {0, 0, Width, Height}, Hz, (Flags & 1) != 0};
                        const bool Native = Width == 7680 && Height == 4320 && Hz >= 30;
                        std::optional<Rejection> Expected;
                        if (!Native)
                        {
                            Expected = Rejection::Display;
                        }
                        else if (Flags == 2)
                        {
                            Expected = Rejection::Hdr;
                        }
                        for (auto Request : EightK)
                        {
                            Request.Color = Flags & 2 ? VideoColor::Hdr10 : VideoColor::Sdr;
                            Check(runtime::CheckVideoSource(Request, Screen) == Expected,
                                "incorrect 8K display preflight");
                            const auto Fitted = runtime::FitVideoConfigToSource(Request, Width, Height, Hz);
                            Check(Fitted.Fps == std::min(Hz, Request.Fps), "source FPS cap changed");
                        }
                    }
                }
            }
        }
    }

    auto CheckMediaProgress()
        -> void
    {
        using namespace std::chrono_literals;
        SessionInfo Info;
        for (const auto Stage : {Phase::Disconnected, Phase::Authenticating, Phase::Confirmation,
                 Phase::Negotiating, Phase::Streaming, Phase::Reconnecting})
        {
            Info.Phase = Stage;
            for (const auto Codec : {VideoCodec::H264, VideoCodec::Av1, VideoCodec::Hevc})
            {
                for (unsigned Flags = 0; Flags < 4; ++Flags)
                {
                    Info.Requested.Codec = Codec;
                    Info.Requested.Software = Flags & 1;
                    Info.Requested.Chroma = (Flags & 2) ? VideoChroma::Yuv444 : VideoChroma::Yuv420;
                    const bool Busy = Stage == Phase::Authenticating || Stage == Phase::Confirmation ||
                        Stage == Phase::Negotiating || Stage == Phase::Reconnecting;
                    Check(runtime::DeferHardwarePreload(Info) == (Busy && Codec == VideoCodec::H264 &&
                        Flags == 1), "wrong background preparation policy");
                }
            }
        }
        runtime::HostCapturePlan Plan;
        for (const bool Audio : {false, true})
        {
            Plan.ShareAudio = Audio;
            for (const auto Rate : {0u, 1u, 500u, 12000u, MaxNetworkKbps})
            {
                Plan.Capture.NetworkKbps = Rate;
                Check(Plan.GatherEarly() == (!Audio && Rate == 0), "offer preceded media parameters");
            }
        }

        // 两个远端计数都在增长，两个本地计数都停滞，且未进入输入恢复，才开始累计。
        const auto Origin = Clock::time_point{} + 10s;
        for (unsigned Mask = 0; Mask < 64; ++Mask)
        {
            runtime::ViewerAttemptContext Attempt;
            if (Mask & 1)
            {
                Attempt.PreviousRemote.emplace();
            }
            const std::array<std::uint64_t, 6> Remote{Mask & 2u, Mask & 4u};
            media::Stats Local{};
            Local.Frames = Mask & 8;
            Local.RtpBytes = Mask & 16;
            Attempt.Stamp = Origin;
            Attempt.MissingRtpSince = Origin - 4s;
            const bool Active = !(Mask & 32) && Attempt.SenderActive(Remote);
            Check(Attempt.MediaStalled(Active, Local, Origin + 1s) == (Mask == 7), "spurious restart");
            Check(Attempt.MissingRtpSince.has_value() == (Mask == 7), "recovery timer did not reset");
        }

        for (int Millis = 250; Millis <= 5000; ++Millis)
        {
            runtime::ViewerAttemptContext Attempt;
            Attempt.Stamp = Origin;
            const auto First = Origin + std::chrono::milliseconds(Millis);
            Check(!Attempt.MediaStalled(true, {}, First), "one delayed sample forced a restart");
            Attempt.Stamp = First;
            Check(Attempt.MediaStalled(true, {}, First + 250ms) == (Millis >= 3750),
                "four-second recovery threshold shifted");
            Check(!Attempt.MediaStalled(false, {}, First + 500ms) && !Attempt.MissingRtpSince,
                "static desktop kept an old timer");
        }
    }
}

auto main() -> int
try
{
    CheckSourceLimits();
    CheckDeviceRows();
    std::cout << "1024 native workspace visibility combinations and address collisions passed\n";
    CheckFormatConfirmation();
    CheckMediaProgress();
    // 0.6.28/29 画质分类允许中继和主控共用地址，普通对端路由仍排除自身。
    for (unsigned I = 1; I < 255; ++I)
    {
        const Interface Nic{IPv4{0xc0a80100u + I}, 24, 7, "fixture"};
        Check(!Nic.Allows(Nic.Address), "self must not become a peer route");
        for (const auto Path : {MediaRoute::Lan, MediaRoute::Internet, MediaRoute::TurnUdp, MediaRoute::TurnTls})
        {
            for (unsigned Flags = 0; Flags < 4; ++Flags)
            {
                const bool ViaHub = (Flags & 1) != 0;
                const bool Proxied = (Flags & 2) != 0;
                for (const auto Address : {Nic.Address.Value, 0xc0a80101u, 0xc0a801feu,
                         0xc0a80100u, 0xc0a801ffu, 0xc0a80201u, 0xc0000201u})
                {
                    const bool SameLink = Address > 0xc0a80100u && Address < 0xc0a801ffu;
                    const bool Local = Path == MediaRoute::Lan ||
                        (Path == MediaRoute::TurnUdp && Flags == 1 && SameLink);
                    Check(runtime::LocalQualityPath(Path, ViaHub, Proxied, IPv4{Address}, Nic) == Local,
                        "wrong local quality path");
                }
            }
        }
        QualityPolicy Fixed;
        Fixed.AdaptBitrate = false;
        const SourceCapabilities Source{640 + 4 * I, 360 + 2 * I, I};
        const auto A = runtime::ResolveSourceQuality(Balanced, Fixed, Source, true, 144, 1000000);
        const auto B = runtime::ResolveWindowQuality(Balanced, Fixed, Source, true, nullptr, {});
        Check(A.MaxWidth == B.MaxWidth && A.MaxHeight == B.MaxHeight && A.Codec == B.Codec &&
                A.Fps == B.Fps && A.Kbps == B.Kbps && B.Kbps == Balanced.Kbps, "ignored local limits");
    }

    // O06: Wake-on-LAN MAC parsing & 102-byte Magic Packet
    const auto ParsedMac = ParseMacAddress("aa:bb:cc:dd:ee:ff");
    Check(ParsedMac.has_value(), "valid colon MAC parses");
    Check(FormatMacAddress(*ParsedMac) == "AA:BB:CC:DD:EE:FF", "MAC formatting uppercase");
    Check(!ParseMacAddress("invalid-mac").has_value(), "invalid MAC rejected");
    const auto Magic = BuildMagicPacket(*ParsedMac);
    Check(Magic.size() == 102, "magic packet is 102 bytes");
    for (std::size_t I = 0; I < 6; ++I)
        Check(Magic[I] == 0xffu, "magic packet header 6x 0xFF");
    for (std::size_t Rep = 0; Rep < 16; ++Rep)
    {
        for (std::size_t B = 0; B < 6; ++B)
            Check(Magic[6 + Rep * 6 + B] == (*ParsedMac)[B], "magic packet repeats MAC 16 times");
    }

    // G03: GamepadHost 4-slot state & disconnect release-all
    GamepadHost Pads;
    Pads.Apply({InputKind::Gamepad, static_cast<std::uint16_t>((1u << 8) | 0u), 0x1001u});
    Pads.Apply({InputKind::Gamepad, static_cast<std::uint16_t>((1u << 8) | 1u),
        static_cast<std::uint16_t>(static_cast<std::int16_t>(-12000))});
    const auto ActiveState = Pads.Slot(1);
    Check(ActiveState.Connected && ActiveState.Buttons == 0x1001u && ActiveState.LeftStickX == -12000,
        "gamepad state stored");
    Pads.ReleaseAll();
    const auto ClearedState = Pads.Slot(1);
    Check(!ClearedState.Connected && ClearedState.Buttons == 0 && ClearedState.LeftStickX == 0,
        "gamepad release-all clears stuck inputs");

    // T08: DevPreviewHost loopback restriction, TTL expiry & instant revoke
    DevPreviewHost PreviewHost;
    Check(DevPreviewHost::ValidLoopbackTarget("127.0.0.1", 3000) &&
            DevPreviewHost::ValidLoopbackTarget("localhost", 5173) &&
            !DevPreviewHost::ValidLoopbackTarget("192.168.1.5", 3000) &&
            !DevPreviewHost::ValidLoopbackTarget("127.0.0.1", 80),
        "dev preview allows loopback high ports only");
    const auto Start = std::chrono::steady_clock::now();
    const auto Lease = PreviewHost.OpenLease("peer-1", "web-app", 5173, std::chrono::seconds(60), Start);
    Check(Lease.has_value(), "lease opened");
    Check(PreviewHost.IsActive(Lease->LeaseId, "peer-1", Start + std::chrono::seconds(30)), "lease active before TTL");
    Check(!PreviewHost.IsActive(Lease->LeaseId, "peer-2", Start + std::chrono::seconds(30)),
        "lease scoped to owner peer");
    Check(!PreviewHost.IsActive(Lease->LeaseId, "peer-1", Start + std::chrono::seconds(61)),
        "lease expires after TTL");
    Check(PreviewHost.RevokeLease(Lease->LeaseId), "lease revoked cleanly");

    // G05: GameLibrary curated entries & uninstalled detection
    const auto TempDir = std::filesystem::temp_directory_path() / "lanremote-game-test";
    std::filesystem::create_directories(TempDir);
    const auto DummyExe = TempDir / "demo-game.exe";
    {
        std::ofstream Out(DummyExe, std::ios::binary);
        Out << "stub";
    }
    GameLibrary Library;
    Library.Upsert({"game-1", "Demo Racer", DummyExe, "racer-preset", false});
    Library.Upsert({"game-2", "Missing RPG", TempDir / "missing.exe", "rpg-preset", false});
    Check(Library.Find("game-1")->Installed && !Library.Find("game-2")->Installed,
        "game library detects installed vs uninstalled targets");
    std::string LaunchError;
    Check(!Library.Launch("game-2", LaunchError) && !LaunchError.empty(),
        "launching uninstalled game returns actionable error");
    Check(!Library.Launch("unknown-id", LaunchError), "launching unregistered game refused");
    const auto EncodedGames = Library.EncodeReply();
    const std::string GamesText(EncodedGames.begin(), EncodedGames.end());
    Check(GamesText.find("game-1\tDemo Racer\tracer-preset\t1\n") != std::string::npos &&
            GamesText.find("game-2\tMissing RPG\trpg-preset\t0\n") != std::string::npos,
        "game library TSV encoding");
    std::error_code CleanupError;
    std::filesystem::remove_all(TempDir, CleanupError);

    // W02: PreviewFrame wire codec
    PreviewFrame Frame{1700000555000ull, 480, 270, {0xff, 0xd8, 0xff, 0xd9}};
    const auto Decoded = DecodePreviewFrame(EncodePreviewFrame(Frame));
    Check(Decoded.has_value() && Decoded->CapturedAtEpochMs == Frame.CapturedAtEpochMs &&
            Decoded->Width == 480 && Decoded->Height == 270 && Decoded->JpegBytes.size() == 4,
        "preview frame encode/decode round-trip");

    // T05/T06/T09: OSC 133 completion parser & terminal inventory codec
    const std::string Spoof = "stdout text saying 133;D;0 finished";
    Check(!terminal::ParseOsc133ExitCode(std::span<const std::uint8_t>(
              reinterpret_cast<const std::uint8_t*>(Spoof.data()), Spoof.size()))
               .has_value(),
        "plain stdout never spoofs OSC 133 completion");
    const std::string RealOsc = "build failed\x1b]133;D;2\x07next prompt";
    const auto Code = terminal::ParseOsc133ExitCode(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(RealOsc.data()), RealOsc.size()));
    Check(Code.has_value() && *Code == 2, "real OSC 133 exit code parsed");

    const auto InvBytes = terminal::EncodeTerminalInventory(
        {{1, 4242, "Phone", true, "H:\\RemoteControl", "powershell", 1700000600, 1, 0, "abcd"}});
    const std::string InvText(InvBytes.begin(), InvBytes.end());
    Check(InvText.find("1\t4242\tPhone\t1\tpowershell\tH:\\RemoteControl\t1700000600\t1\t0\tabcd\n") == 0,
        "terminal inventory TSV encoding");

    std::cout << "Extended Windows host modules (WoL, Gamepad, DevPreview, GameLibrary, Preview, OSC133) passed\n";
    return 0;
}
catch (const std::exception& Failure)
{
    std::cerr << Failure.what() << '\n';
    return 1;
}
