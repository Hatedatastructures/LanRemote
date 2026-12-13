#include "DevPreviewHost.hpp"
#include "GameLibrary.hpp"
#include "GamepadHost.hpp"
#include "PreviewSnapshot.hpp"
#include "WakeOnLan.hpp"
#include <LanRemote/Terminal/TerminalHost.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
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
}

auto main() -> int
try
{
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
