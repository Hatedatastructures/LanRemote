#ifdef _WIN32
#include <LanRemote/Platform/Windows/Runtime.hpp>
#else
#include <LanRemote/Controller/Viewer.hpp>
#include <LanRemote/Signaling/Control.hpp>

#include <openssl/rand.h>
#include <atomic>
#endif

#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

namespace
{

    using namespace std::chrono_literals;
    using lr::Clock;
    using lr::Phase;
    namespace fs = std::filesystem;

    void Publish(const fs::path& Path, std::string_view Value)
    {
        auto Temporary = Path;
        Temporary += ".tmp";
        std::ofstream Out(Temporary, std::ios::binary | std::ios::trunc);
        Out << Value;
        Out.close();
        if (!Out)
            throw std::runtime_error("could not write test fixture");
        fs::rename(Temporary, Path);
    }

    std::string Read(const fs::path& Path)
    {
        std::ifstream In(Path, std::ios::binary);
        return {std::istreambuf_iterator<char>(In), {}};
    }

    template <class Condition>
    void Await(Condition Check, const char* Label, std::chrono::seconds Duration = 25s)
    {
        const auto Deadline = Clock::now() + Duration;
        while (!Check())
        {
            if (Clock::now() >= Deadline)
                throw std::runtime_error(std::string("timed out waiting for ") + Label);
            std::this_thread::sleep_for(35ms);
        }
    }

#ifdef _WIN32
    void Run(const fs::path& Directory, lr::IPv4 Local, unsigned Prefix, unsigned Index)
    {
        lr::windows::Interface Interface{Local, static_cast<std::uint8_t>(Prefix), Index,
            "Isolated test interface"};
        lr::windows::DesktopOptions Options;
        Options.TestInterface = Interface;
        Options.TestPattern = true;
        Options.TestInput = [&](lr::Input Event)
        {
            if (Event.Kind == lr::InputKind::Move && Event.A == 24500 && Event.B == 43500)
            {
                std::ofstream(Directory / "input-seen") << "expected absolute input";
            }
        };
        Await([&] { return fs::exists(Directory / "controller-fingerprint"); }, "test controller identity");
        const auto Expected = lr::Unhex(Read(Directory / "controller-fingerprint"));
        if (!Expected)
            throw std::runtime_error("invalid fixture pin");
        lr::windows::DesktopService Desktop(Directory / "windows-test-profile", "LanRemote Windows fixture",
            std::move(Options));
        Desktop.Listen(Interface);
        Desktop.StartPairing(90s);
        Await([&] { return Desktop.Snapshot().Pairing.has_value(); }, "Windows pairing window");
        const auto Pairing = Desktop.Snapshot().Pairing;
        if (!Pairing)
            throw std::runtime_error("pairing window closed");
        Publish(Directory / "pair-once", Pairing->Str());
        const auto Approve = [&](bool PairingRequest)
        {
            const auto Request = Desktop.Snapshot().Confirmation;
            if (!Request)
                return false;
            if (Request->Peer.Fingerprint != *Expected || Request->Pairing != PairingRequest)
            {
                Desktop.Confirm(Request->Id, false);
                throw std::runtime_error("unexpected test peer or operation");
            }
            Desktop.Confirm(Request->Id, true);
            return true;
        };
        Await([&] { return Approve(true); }, "verified controller pairing prompt");
        Await(
            [&]
            {
                const auto State = Desktop.Snapshot();
                return !State.Peers.empty() && !State.Confirmation;
            },
            "Windows trust to persist");
        std::cout << "Windows approved pinned Linux identity\n";
        Await([&] { return Approve(false); }, "verified controller connection prompt");
        Await([&] { return fs::exists(Directory / "input-seen"); }, "real Linux DataChannel input");
        const auto State = Desktop.Snapshot();
        if (State.Session.Phase != Phase::Streaming)
            throw std::runtime_error("input arrived outside a streaming session");
        std::cout << "Windows received the expected Linux input in generation " << State.Session.Generation
                  << '\n';
        Desktop.Revoke(*Expected);
        Await(
            [&]
            {
                return Desktop.Snapshot().Peers.empty() &&
                    Desktop.Snapshot().Session.Phase == Phase::Disconnected;
            },
            "Windows revocation");
        std::cout << "Windows revoked trust and stopped the session\n";
    }
#else
    constexpr lr::IPv4 Loopback{0x7f000001};

    lr::Digest RandomDigest()
    {
        lr::Digest Data{};
        if (RAND_bytes(Data.data(), static_cast<int>(Data.size())) != 1)
            throw std::runtime_error("random bytes unavailable");
        return Data;
    }

    lr::asio::awaitable<void> ServeSynthetic(fs::path Directory, lr::IPv4 Local, lr::Digest Expected)
    {
        using namespace lr;
        constexpr std::string_view Name = "LanRemote synthetic fixture";
        const auto Identity = CreateIdentity(Name);
        TlsContext Tls(Identity, true);
        const auto Executor = co_await asio::this_coro::executor;
        const auto Address = asio::ip::make_address_v4(Local.Str());
        const auto BindPort = [&](std::uint16_t Port) -> std::uint16_t
        {
            return Local == Loopback ? 0 : Port;
        };
        Tcp::acceptor Pairing(Executor, {Address, BindPort(PairingPort)});
        Tcp::acceptor Control(Executor, {Address, BindPort(ControlPort)});
        const auto Token = DatedPairToken(RandomDigest(),
            std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()) + 90s);
        Publish(Directory / "pair-once",
            PairCode{{Local, Pairing.local_endpoint().port()}, Identity.Fingerprint, Token}.Str());
        {
            auto Wire = std::make_shared<ControlChannel>(Executor, Tls, true);
            co_await Pairing.async_accept(Wire->Socket(), asio::use_awaitable);
            co_await Wire->Handshake([Expected](const Digest& Got) { return Got == Expected; }, 5s);
            const auto Message = co_await Wire->Read(5s);
            if (Message.Kind != Kind::PairNamed || ReadPairRequest(Message.Body).second != Token)
                throw ProtocolError("invalid fixture pairing request");
            co_await Wire->Write(Kind::Pending, ToBytes(Name), 5s);
            co_await Wire->Write(Kind::Paired, MakePaired(Name, Control.local_endpoint().port()), 5s);
            Wire->Close();
        }
        auto Wire = std::make_shared<ControlChannel>(Executor, Tls, true);
        co_await Control.async_accept(Wire->Socket(), asio::use_awaitable);
        co_await Wire->Handshake([Expected](const Digest& Got) { return Got == Expected; }, 5s);
        const auto Incoming = co_await Wire->Read(5s);
        const auto Advanced = Incoming.Kind == Kind::ConnectAdvanced;
        if (!Advanced && Incoming.Kind != Kind::Connect)
            throw ProtocolError("expected H.264 fixture connection");
        auto Quality = (Advanced ? ReadAdvancedConnect(Incoming.Body) : ReadConnect(Incoming.Body)).Quality;
        if (Quality.Codec != VideoCodec::H264)
            throw ProtocolError("fixture requires H.264");
        Quality.Software = true;
        // Exercise advanced signaling with a fixed-rate sender on stock Linux GStreamer.
        Quality.NetworkKbps = 0;
        co_await Wire->Write(Kind::Pending, {}, 5s);
        const auto Peer = IPv4::Parse(Wire->Socket().remote_endpoint().address().to_string());
        if (!Peer)
            throw std::runtime_error("fixture controller is missing its IPv4 address");
        std::atomic_bool Seen{false};
        media::Options Media;
        Media.Sending = true;
        Media.Video = Quality;
        Media.Local = Local;
        Media.Peer = *Peer;
        Media.TestPattern = true;
        Media.ExactVideo = Advanced;
        Media.EncoderLimitKbps = Quality.Kbps;
        Media.Input = [&](Input Event)
        {
            if (Event.Kind == InputKind::Move && Event.A == 24500 && Event.B == 43500)
                Seen = true;
        };
        lr::media::Endpoint Endpoint(std::move(Media));
        Endpoint.Start();
        Accepted Accepted{Quality.MaxWidth, Quality.MaxHeight, Quality.Fps, Quality.Kbps, RandomDigest(),
            "Synthetic H.264", Quality.Kbps};
        co_await Wire->Write(Advanced ? Kind::AcceptedAdvanced : Kind::Accepted,
            Advanced ? MakeAdvancedAccepted(Accepted, VideoCodec::H264) : MakeAccepted(Accepted), 5s);
        Endpoint.Offer();
        asio::steady_timer Next(Executor);
        const auto Deadline = Clock::now() + 12s;
        bool Sent = false;
        while (!Sent && Clock::now() < Deadline)
        {
            Endpoint.Poll();
            if (auto Description = Endpoint.LocalDescription())
            {
                co_await Wire->Write(Kind::Offer, ToBytes(*Description), 5s);
                Sent = true;
            }
            else
            {
                Next.expires_after(20ms);
                co_await Next.async_wait(asio::use_awaitable);
            }
        }
        if (!Sent)
            throw std::runtime_error("fixture SDP did not complete");
        const auto Answer = co_await Wire->Read(12s);
        if (Answer.Kind != Kind::Answer)
            throw ProtocolError("expected fixture SDP answer");
        Endpoint.SetRemote(String(Answer.Body));
        const auto Playback = Clock::now() + 20s;
        while (Clock::now() < Playback)
        {
            Endpoint.Poll();
            if (Endpoint.Connected() && Endpoint.DataReady())
                break;
            Next.expires_after(20ms);
            co_await Next.async_wait(asio::use_awaitable);
        }
        if (!Endpoint.Connected() || !Endpoint.DataReady())
            throw std::runtime_error("fixture media did not connect");
        for (unsigned Sample = 0; Sample < 20; ++Sample)
        {
            const auto Ping = co_await Wire->Read(5s);
            if (Ping.Kind != Kind::Ping || !Ping.Body.empty())
                throw ProtocolError("expected fixture heartbeat");
            if (Seen)
            {
                Publish(Directory / "input-seen", "expected absolute input");
                Bytes Revoked{static_cast<std::uint8_t>(Rejection::Untrusted)};
                co_await Wire->Write(Kind::Reject, std::move(Revoked), 5s);
                std::cout << "Synthetic host received DataChannel input and closed the authorized session\n";
                co_return;
            }
            const auto Stats = Endpoint.ReadStats();
            const std::array Totals{Stats.Frames, Stats.RtpBytes, static_cast<std::uint64_t>(Quality.Kbps),
                std::uint64_t{0}};
            Bytes Pong;
            for (const auto Counter : std::span(Totals).first(Advanced ? 4 : 2))
                for (auto Shift = 56; Shift >= 0; Shift -= 8)
                    Pong.push_back(static_cast<std::uint8_t>(Counter >> Shift));
            co_await Wire->Write(Kind::Pong, std::move(Pong), 5s);
            Endpoint.Poll();
        }
        throw std::runtime_error("fixture received no viewer input");
    }

    void RunSynthetic(const fs::path& Directory, lr::IPv4 Local)
    {
        Await([&] { return fs::exists(Directory / "controller-fingerprint"); }, "test controller identity");
        const auto Expected = lr::Unhex(Read(Directory / "controller-fingerprint"));
        if (!Expected)
            throw std::runtime_error("invalid fixture pin");
        lr::asio::io_context Context;
        auto Result =
            lr::asio::co_spawn(Context, ServeSynthetic(Directory, Local, *Expected), lr::asio::use_future);
        Context.run();
        Result.get();
    }

    void Run(const fs::path& Directory, lr::IPv4 Local, unsigned Prefix, unsigned)
    {
        auto Id = lr::CreateIdentity("LanRemote Linux fixture");
        Publish(Directory / "controller-fingerprint", lr::Hex(Id.Fingerprint));
        std::atomic_bool Saved{false};
        const bool StateOnly = Local == Loopback && fs::exists(Directory / "state-only");
        std::atomic_uint StreamingChanges{0};
        std::atomic_bool Ended{false};
        lr::viewer::Client Viewer({"LanRemote Linux fixture", std::move(Id), {},
            [&](const auto& Peers) { Saved = Peers.size() == 1; },
            [=](lr::IPv4 Address) -> std::optional<lr::IPv4>
            {
                if (Local == Loopback) return Address == Loopback ? std::optional{Local} : std::nullopt;
                if (!Address.IsLocalRange() || !Address.SharesPrefix(Local, Prefix) || Address == Local)
                    return {};
                return Local;
            },
            [&]
            {
                const auto PhaseNow = Viewer.ReadSnapshot().Phase;
                if (PhaseNow == Phase::Streaming)
                    ++StreamingChanges;
                if (PhaseNow == Phase::Disconnected && StreamingChanges != 0)
                    Ended = true;
            },
            !StateOnly});
        Await([&] { return fs::exists(Directory / "pair-once"); }, "host pairing window");
        const auto Code = lr::PairCode::Parse(Read(Directory / "pair-once"));
        if (!Code || Code->HubCertificate)
            throw std::runtime_error("invalid LAN pairing code");
        fs::remove(Directory / "pair-once");
        Viewer.Pair(*Code);
        try
        {
            Await([&] { return Viewer.ReadSnapshot().Peers.size() == 1; }, "Linux pairing");
            const auto Paired = Viewer.ReadSnapshot();
            const auto& Peers = Paired.Peers;
            if (!Saved || Paired.PeerRevision != 1 || Peers.front().Fingerprint != Code->Fingerprint)
                throw std::runtime_error("Linux trust did not commit");
            Viewer.Connect(Peers.front().Fingerprint, Peers.front().Address, lr::Balanced);
            Await(
                [&]
                {
                    const auto State = Viewer.ReadSnapshot();
                    return State.Phase == Phase::Streaming && State.Video.Frames >= 10;
                },
                "Linux decoded frames");
            if (Local == Loopback)
            {
                const auto First = Viewer.ReadSnapshot();
                Await([&] { return Viewer.ReadSnapshot().Video.Frames > First.Video.Frames; },
                    "heartbeat stats advanced");
                Await([&] { return StreamingChanges >= (StateOnly ? 1u : 2u); }, "stream notification");
            }
            const auto State = Viewer.ReadSnapshot();
            if (State.PeerRevision != Paired.PeerRevision || State.Peers.size() != 1 ||
                State.Peers.front().Fingerprint != Peers.front().Fingerprint)
                throw std::runtime_error("unexpected trust change during streaming");
            std::cout << "Linux received " << State.Video.Frames << " frames " << State.Video.Width << 'x'
                      << State.Video.Height << " via " << State.Video.Backend << '\n';
            Viewer.SendInputEvent({lr::InputKind::Move, 24500, 43500}, State.Generation);
            Await([&] { return fs::exists(Directory / "input-seen"); }, "host input observation");
            Await([&] { return Viewer.ReadSnapshot().Phase == Phase::Disconnected; }, "revoked session");
            if (Local == Loopback)
            {
                Await([&] { return Ended.load(); }, "terminal notification");
                if (StateOnly && StreamingChanges != 1)
                    throw std::runtime_error("redundant streaming notification");
                std::cout << "Streaming notifications " << StreamingChanges << ", state only " << StateOnly << '\n';
            }
            std::cout << "Linux stopped after the host revoked the session\n";
        }
        catch (const std::exception&)
        {
            std::cerr << "Linux session status: " << Viewer.ReadSnapshot().Status << '\n';
            throw;
        }
    }
#endif

} // namespace

int main(int Count, char** Args)
{
    try
    {
#ifndef _WIN32
        if (Count == 4 && std::string_view(Args[1]) == "--synthetic-host")
        {
            const auto Address = lr::IPv4::Parse(Args[3]);
            if (!Address || (!Address->IsLocalRange() && *Address != Loopback))
                throw std::runtime_error("fixture requires a private IP or loopback");
            RunSynthetic(fs::canonical(Args[2]), *Address);
            return 0;
        }
#endif
        if (Count != 5)
            throw std::runtime_error(
                "expected isolated test directory, local IPv4, prefix and interface index");
        const auto Directory = fs::canonical(Args[1]);
        const auto Local = lr::IPv4::Parse(Args[2]);
        const auto Prefix = std::stoul(Args[3]);
        const auto Index = std::stoul(Args[4]);
        const bool Private = Local && Local->IsLocalRange();
#ifndef _WIN32
        const bool Synthetic = Local == Loopback;
#else
        constexpr bool Synthetic = false;
#endif
        if ((!Private && !Synthetic) || Prefix == 0 || Prefix > 31 || !Index)
            throw std::runtime_error("expected an isolated private IPv4 interface");
        Run(Directory, *Local, Prefix, Index);
        return 0;
    }
    catch (const std::exception& Error)
    {
        std::cerr << Error.what() << '\n';
        return 1;
    }
}
