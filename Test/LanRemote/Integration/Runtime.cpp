#include <LanRemote/Platform/Windows/Runtime.hpp>
#include <LanRemote/Platform/Windows/Detail/ReceiverInterface.hpp>

#include <atomic>
#include <fstream>
#include <iostream>
#include <random>
#include <thread>

using namespace lr;
using namespace lr::windows;
using namespace std::chrono_literals;

const Interface Loopback{{0x7f000001}, 32, 0, "Loopback fixture"};

void VerifyReceiverPreference()
{
    constexpr std::string_view Adapter = "{00000000-0000-0000-0000-000000000001}";
    constexpr std::string_view Other = "{00000000-0000-0000-0000-000000000002}";
    const auto Identify = [=](unsigned Index) { return Index == 7 ? Adapter : Other; };
    const auto Previous = *IPv4::Parse("192.168.20.12");
    const auto Current = *IPv4::Parse("192.168.20.13");
    const auto Legacy = ReceiverInterfacePreference::Decode(Previous.Str());
    const ReceiverInterfacePreference Saved{std::string(Adapter), Previous};
    const auto Restored = ReceiverInterfacePreference::Decode(Saved.Encode());
    const std::array Interfaces{Interface{Previous, 24, 12, "Other"}, Interface{Current, 24, 7, "Selected"},
        Interface{Previous, 24, 7, "Selected"}};
    const std::span Available(Interfaces);
    if (!Legacy || !Restored || ReceiverInterfacePreference::Decode("") ||
        Legacy->Find(Available, Identify) != &Interfaces[0] ||
        Restored->Find(Available.first(1), Identify) ||
        Restored->Find(Available.first(2), Identify) != &Interfaces[1] ||
        Restored->Find(Available, Identify) != &Interfaces[2])
    {
        throw std::runtime_error("receiver interface restore did not preserve the saved adapter selection");
    }
}

template <class Check>
void WaitFor(Check Condition, DesktopService& Host, DesktopService& Viewer, std::string_view Label,
    int Seconds = 8)
{
    const auto Until = Clock::now() + std::chrono::seconds(Seconds);
    while (Clock::now() < Until)
    {
        if (Condition(Host.Snapshot(), Viewer.Snapshot()))
            return;
        std::this_thread::sleep_for(20ms);
    }
    throw std::runtime_error(
        std::string(Label) + " | host=" + Host.Snapshot().Status + " | viewer=" + Viewer.Snapshot().Status);
}

int main()
try
{
    VerifyReceiverPreference();
    const auto Path = std::filesystem::temp_directory_path() /
        ("LanRemote-runtime-" + std::to_string(std::random_device{}()));
    if (!std::filesystem::create_directory(Path))
        throw std::runtime_error("test profile already exists");

    struct Cleanup
    {
        std::filesystem::path Path;

        ~Cleanup()
        {
            std::error_code Error;
            std::filesystem::remove_all(Path, Error);
        }
    } Cleanup{Path};

    Digest Certificate{};
    Certificate[0] = 0x42;
    const InternetSettings Saved{true, *IPv4::Parse("1.0.0.1"), *IPv4::Parse("8.8.4.4"), 3478, 5349,
        "local fixture", "never-log-this-test-password", Certificate};
    const auto SettingsFile = Path / "internet.bin";
    SaveInternet(SettingsFile, Saved);
    const auto Settings = LoadInternet(SettingsFile);
    std::ifstream Encrypted(SettingsFile, std::ios::binary);
    const std::string Content(std::istreambuf_iterator<char>(Encrypted), {});
    if (!Settings.Enabled || Settings.Address != Saved.Address || Settings.Relay != Saved.Relay ||
        Settings.User != Saved.User || Settings.Password != Saved.Password ||
        Settings.RelayCertificate != Certificate || Content.empty() ||
        Content.find(Saved.Password) != Content.npos ||
        !TurnUri(Settings, 50000).starts_with("turn://local%20fixture:"))
    {
        throw std::runtime_error("TURN settings encryption or restoration failed");
    }

    const auto [TestControl, TestPair] = []
    {
        asio::io_context Context;
        const Tcp::endpoint Address(asio::ip::address_v4::loopback(), 0);
        Tcp::acceptor Control(Context, Address, false), Pairing(Context, Address, false);
        return std::pair{Control.local_endpoint().port(), Pairing.local_endpoint().port()};
    }();
    DesktopOptions Options{TestControl, TestPair, Loopback, true, {}, {}};
    DesktopService Viewer(Path / "viewer", "Loopback viewer", Options);
    const auto ViewerId = Viewer.Fingerprint();
    Digest HostId{};
    {
        DesktopService Host(Path / "host", "Loopback host", Options);
        HostId = Host.Fingerprint();
        Host.Listen(Loopback);
        WaitFor([](auto HostState, auto) { return HostState.LanListening; }, Host, Viewer,
            "loopback listener did not open");
        Host.StartPairing(1s);
        WaitFor([](auto HostState, auto) { return HostState.Pairing.has_value(); }, Host, Viewer,
            "pair entry did not open");
        const auto Expired = *Host.Snapshot().Pairing;
        WaitFor([](auto HostState, auto) { return !HostState.Pairing; }, Host, Viewer,
            "pair entry did not expire");
        Viewer.Pair(Expired);
        WaitFor(
            [](auto, auto ViewerState)
            {
                return ViewerState.Peers.empty() &&
                    ViewerState.Status == "pairing code passed its advertised deadline";
            },
            Host, Viewer, "expired pairing code was accepted");

        Host.StartPairing(10s);
        WaitFor([](auto HostState, auto) { return HostState.Pairing.has_value(); }, Host, Viewer,
            "pair entry did not reopen");
        const auto Code = *Host.Snapshot().Pairing;
        auto Wrong = Code;
        Wrong.Fingerprint[0] ^= 0xff;
        Viewer.Pair(Wrong);
        WaitFor([](auto, auto ViewerState)
            { return ViewerState.Status.find("certificate") != std::string::npos; }, Host, Viewer,
            "wrong certificate was accepted");

        Viewer.Pair(Code);
        WaitFor(
            [](auto HostState, auto ViewerState)
            {
                return HostState.Confirmation && HostState.Confirmation->Pairing &&
                    ViewerState.Status == "waiting for local confirmation: Loopback host";
            },
            Host, Viewer, "verified host name and local confirmation did not appear");
        Host.Confirm(Host.Snapshot().Confirmation->Id, true);
        WaitFor([](auto HostState, auto ViewerState)
            { return HostState.Peers.size() == 1 && ViewerState.Peers.size() == 1; }, Host, Viewer,
            "pairing was not persisted");
        Viewer.Pair(Code);
        WaitFor([](auto, auto ViewerState) { return ViewerState.Status == "pairing code already used"; },
            Host, Viewer, "pairing code replay succeeded");
        Host.SetDirect(ViewerId, true);
        WaitFor([](auto HostState, auto) { return HostState.Peers.front().Direct; }, Host, Viewer,
            "direct authorization was not persisted");
    }
    DesktopService Restored(Path / "host", "Loopback host after restart", Options);
    if (Restored.Fingerprint() != HostId || Restored.Snapshot().Peers.size() != 1 ||
        !Restored.Snapshot().Peers.front().Direct)
    {
        throw std::runtime_error("trust record did not survive restart");
    }
    std::cout
        << "Runtime pairing, certificate pinning, expiration, replay rejection and DPAPI restart passed\n";
    return 0;
}
catch (const std::exception& Error)
{
    std::cerr << Error.what() << '\n';
    return 1;
}
