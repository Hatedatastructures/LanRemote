#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Platform/Windows/Display.hpp>
#include <LanRemote/Platform/Windows/DevicePreferences.hpp>
#include <LanRemote/Platform/Windows/Runtime.hpp>
#include <LanRemote/Platform/Windows/Credentials.hpp>
#include <LanRemote/Core/Quality.hpp>
#include <LanRemote/Signaling/Control.hpp>
#include "SessionPerformance.hpp"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
#include <utility>
#include <vector>

namespace
{

    using namespace lr;
    using namespace lr::windows;
    using namespace std::chrono_literals;
    const Interface Loopback{{0x7f000001}, 32, 0, "Test loopback"};
    constexpr unsigned RejectedVideoJitter = 128;
    constexpr QualityPolicy FixedQuality{VideoSizeMode::Fixed, false, false, false};

    struct TestPorts
    {
        std::uint16_t Control, Pairing;
    };

    TestPorts AvailablePorts()
    {
        asio::io_context Context;
        const Tcp::endpoint Address(asio::ip::address_v4::loopback(), 0);
        Tcp::acceptor Control(Context, Address, false), Pairing(Context, Address, false);
        return {Control.local_endpoint().port(), Pairing.local_endpoint().port()};
    }

    struct FeatureProbe
    {
        std::wstring Mode;
        unsigned Udp = 0, Tls = 0;
        std::optional<Digest> Pin;
        std::filesystem::path HubFixture;

        bool Hub() const
        {
            return Mode.starts_with(L"hub-");
        }

        bool Wan() const
        {
            return Mode.starts_with(L"turn-") || Mode == L"internet-direct" || Hub();
        }

        bool Hdr() const
        {
            return Mode == L"hdr10" || Mode == L"hdr-to-sdr";
        }

        bool VirtualScreen() const
        {
            return Mode == L"virtual" || Mode == L"virtual-missing" || Mode == L"virtual-fallback";
        }

        bool Extensions() const
        {
            return Mode == L"workspace-extensions";
        }

        bool VideoRollback() const
        {
            return Mode == L"video-rollback" || Mode == L"av1-rollback";
        }

        bool Workspace() const
        {
            return Mode == L"workspace" || Mode == L"system-audio";
        }

        bool Display() const
        {
            return Mode == L"display";
        }

        bool Files() const
        {
            return Mode == L"files" || Mode == L"hub-tls";
        }

        bool Performance() const
        {
            return Mode == L"performance";
        }

        bool FastMotion() const
        {
            return Mode == L"motion-fast" || Mode == L"motion-fast-hardware";
        }

        bool Motion() const
        {
            return FastMotion() || Mode == L"motion" || Mode == L"motion-hardware" || Mode == L"motion-switch" ||
                Mode == L"motion-av1" || Mode == L"motion-hevc";
        }

        bool ProtectedReceiver() const
        {
            return Mode == L"protected-receiver";
        }

        bool Soak() const
        {
            return Mode == L"soak";
        }

        bool OffscreenRates() const
        {
            return Mode == L"quality-rates-offscreen";
        }

        bool QualityRates() const
        {
            return Mode == L"quality-rates" || OffscreenRates();
        }

        bool QualityMatrix() const
        {
            return Mode == L"quality-sizes" || QualityRates();
        }

        bool LiveVideo() const
        {
            return Mode == L"live-h264" || Mode == L"live-av1" || Mode == L"live-av1-qhd";
        }

        std::wstring Arguments() const
        {
            if (Mode.empty())
                return {};
            auto Result = L" --feature " + Mode;
            if (Wan())
                Result += L" " + std::to_wstring(Udp) + L" " + std::to_wstring(Tls) + L" " + Wide(Hex(*Pin));
            if (Hub())
                Result += L" \"" + HubFixture.wstring() + L"\"";
            return Result;
        }

        void Apply(DesktopOptions& Options, bool Host) const
        {
            Options.TestHdr = Hdr() && (Host || Mode == L"hdr10");
            Options.AllowVirtualDisplay = Extensions() || (VirtualScreen() && Mode != L"virtual-fallback");
            Options.AdaptiveFallback = !Host && Mode == L"virtual-fallback";
            Options.ShareAudio = Host && Mode == L"system-audio";
            Options.ReceiveAudio = !Host && Workspace();
            Options.MuteAudio = Options.ReceiveAudio;
            Options.ListDisplays = !Host &&
                (Mode == L"workspace" || Extensions() || VideoRollback() || Display() || LiveVideo() ||
                    QualityMatrix() || ProtectedReceiver());
            Options.FileTransfer = Files();
            Options.RequireLocalConsent = Host && ProtectedReceiver();
            Options.ManagedReceiver = Host && ProtectedReceiver();
            if (Host && (Mode == L"workspace" || Extensions() || VideoRollback()))
                Options.TestDisplays = {{0, {0, 0, 1920, 1080}, 60, false, 80.f, 1, true},
                    {0, {-900, 0, 900, 1600}, 60, false, 80.f, 2, false}};
            if (Host && QualityMatrix())
            {
                Options.TestDisplays = {{0, {0, 0, 2880, 1800}, 144, false, 80.f, 1, true, true},
                    {0, {-3840, 0, 3840, 2160}, 240, false, 80.f, 2, false, false}};
                if (QualityRates())
                    Options.TestPatternFps = 240;
            }
            if (!Wan())
                return;
            auto& Settings = Options.Internet;
            Settings = {true, Loopback.Address, Loopback.Address, Udp, Tls, "lanremote-test",
                "test-relay-password", Pin};
            Options.TestInternet = true;
            if (Hub())
            {
                Settings = {};
                Settings.Enabled = Settings.UseHub = true;
                Settings.HubAddress = Loopback.Address;
                Settings.HubCertificate = Pin;
                Settings.HubPort = Tls;
                Settings.UdpPort = Udp;
                if (!Host && Mode == L"hub-pin")
                    (*Settings.HubCertificate)[0] ^= 0xff;
                if (Mode == L"hub-udp")
                    Options.TestFirstRoute = MediaRoute::TurnUdp;
                if (Mode == L"hub-tls")
                {
                    Options.TestFirstRoute = MediaRoute::TurnTls;
                    Settings.RouteMode = RouteMode::Relay;
                }
                Options.TestPublicCandidatesOnly = Mode == L"hub-fallback";
            }
            if (Mode == L"turn-udp" || Mode == L"turn-fallback")
                Options.TestFirstRoute = MediaRoute::TurnUdp;
            if (Mode == L"turn-tls" || Mode == L"turn-pin")
                Options.TestFirstRoute = MediaRoute::TurnTls;
            if (Mode == L"turn-pin" && !Host)
                (*Settings.RelayCertificate)[0] ^= 0xff;
        }
    };

    FeatureProbe ReadFeature(int Count, wchar_t* const* Args)
    {
        for (int Index = 1; Index < Count; ++Index)
        {
            if (std::wstring_view(Args[Index]) != L"--feature")
                continue;
            if (++Index == Count)
                throw std::runtime_error("missing feature name");
            FeatureProbe Feature;
            Feature.Mode = Args[Index];
            if (Feature.Wan())
            {
                if (Index + 3 >= Count)
                    throw std::runtime_error("expected relay ports and certificate fingerprint");
                Feature.Udp = std::stoul(Args[Index + 1]);
                Feature.Tls = std::stoul(Args[Index + 2]);
                Feature.Pin = Unhex(Utf8(Args[Index + 3]));
                if (!Feature.Pin)
                    throw std::runtime_error("invalid test relay fingerprint");
                if (Feature.Hub())
                {
                    if (Index + 4 >= Count)
                        throw std::runtime_error("missing isolated hub identity directory");
                    Feature.HubFixture = Args[Index + 4];
                }
            }
            else if (!Feature.Hdr() && !Feature.VirtualScreen() && !Feature.Workspace() &&
                !Feature.Extensions() && !Feature.VideoRollback() && !Feature.Display() && !Feature.Files() &&
                !Feature.Performance() && !Feature.ProtectedReceiver() && !Feature.Soak() &&
                !Feature.LiveVideo() && !Feature.QualityMatrix() && Feature.Mode != L"adaptive" &&
                Feature.Mode != L"session-ui" && !Feature.Motion())
            {
                throw std::runtime_error("unknown test feature");
            }
            return Feature;
        }
        return {};
    }

    template <class Condition>
    void WaitFor(Condition Predicate, std::string_view Failure, DesktopService& Service,
        std::chrono::seconds Timeout = 12s)
    {
        const auto Deadline = Clock::now() + Timeout;
        while (Clock::now() < Deadline)
        {
            MSG Message{};
            while (PeekMessageW(&Message, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&Message);
                DispatchMessageW(&Message);
            }
            if (Predicate())
                return;
            std::this_thread::sleep_for(20ms);
        }
        throw std::runtime_error(std::string(Failure) + " | " + Service.Snapshot().Status);
    }

    std::string Read(const std::filesystem::path& Path)
    {
        std::ifstream Source(Path);
        return {std::istreambuf_iterator<char>(Source), {}};
    }

    void UseTestClipboard(DesktopOptions& Options, const std::filesystem::path& Path, bool Host)
    {
        Options.DefaultClipboardShare = false;
        const auto ReadPath = Path / (Host ? "clipboard-host-source" : "clipboard-viewer-source");
        const auto WritePath = Path / (Host ? "clipboard-host-result" : "clipboard-viewer-result");
        Options.TestReadClipboard = [ReadPath]
        {
            auto Content = ToBytes(Read(ReadPath));
            if (Content.empty())
                return ClipboardContent{ClipboardResult::Empty, {}};
            return ClipboardContent{ClipboardResult::Success, std::move(Content)};
        };
        Options.TestWriteClipboard = [WritePath](std::span<const std::uint8_t> Content)
        {
            std::ofstream File(WritePath, std::ios::binary);
            File << String(Content);
            File.close();
            return File ? ClipboardResult::Success : ClipboardResult::Unavailable;
        };
    }

    void VerifyClipboard(DesktopService& Viewer, bool ReadRemote, ClipboardResult Expected)
    {
        const auto Before = Viewer.Snapshot().Session;
        Viewer.RequestClipboard(ReadRemote, Before.Generation);
        WaitFor([&] { return Viewer.Snapshot().Session.ClipboardRevision > Before.ClipboardRevision; },
            "no clipboard response", Viewer);
        if (Viewer.Snapshot().Session.ClipboardResult != Expected)
            throw std::runtime_error("unexpected clipboard response");
    }

    void WaitFile(DesktopService& Service, FilePhase Phase, std::string_view Failure)
    {
        WaitFor(
            [&]
            {
                const auto File = Service.Snapshot().Session.File;
                if (File.Phase == FilePhase::Failed && Phase != FilePhase::Failed)
                    throw std::runtime_error("file transfer failed");
                return File.Phase == Phase;
            },
            Failure, Service, 18s);
    }

    void VerifyFiles(DesktopService& Viewer, const std::filesystem::path& Directory, std::uint64_t Generation)
    {
        const auto Input = Directory / L"\u684c\u9762-\U0001f4bb.bin";
        std::string Content(170001, '\0');
        for (std::size_t Index = 0; Index < Content.size(); ++Index)
            Content[Index] = static_cast<char>(Index % 251);
        std::ofstream(Input, std::ios::binary)
            .write(Content.data(), static_cast<std::streamsize>(Content.size()));
        std::ofstream(Directory / "file-reverse-source", std::ios::binary) << "host to viewer";
        WaitFor([&] { return Viewer.Snapshot().Session.File.Available; },
            "authenticated file channel did not open", Viewer);
        Viewer.OfferFile(Input, Generation);
        WaitFile(Viewer, FilePhase::Declined, "unapproved file was not declined");
        if (std::filesystem::exists(Directory / "file-host-destination"))
            throw std::runtime_error("unapproved file reached disk");

        const auto FrameCount = Viewer.Snapshot().Session.Video.Frames;
        std::ofstream(Directory / "approve-next-file").put('1');
        Viewer.OfferFile(Input, Generation);
        WaitFile(Viewer, FilePhase::Complete, "approved file was not committed by the host");
        std::ifstream Destination(Directory / "file-host-destination", std::ios::binary);
        if (std::string(std::istreambuf_iterator<char>(Destination), {}) != Content)
            throw std::runtime_error("file bytes differed");
        std::ofstream(Directory / "send-host-file").put('1');
        WaitFile(Viewer, FilePhase::Incoming, "host file offer was not shown");
        const auto Accepted = Viewer.Snapshot().Session.File;
        const auto Output = Directory / "file-viewer-destination";
        Viewer.ApproveFile(Output, Generation, Accepted.Id);
        WaitFile(Viewer, FilePhase::Complete, "host to viewer file transfer did not complete");
        if (Read(Output) != "host to viewer")
            throw std::runtime_error("viewer did not receive host payload");

        const auto Large = Directory / "file-interrupted-source";
        {
            std::ofstream Source(Large, std::ios::binary);
            Source.seekp(128 * 1024 * 1024 - 1);
            Source.put('A');
        }
        std::ofstream(Directory / "approve-next-file").put('1');
        Viewer.OfferFile(Large, Generation);
        WaitFile(Viewer, FilePhase::Sending, "second upload did not begin");
        Viewer.CancelFile(Generation, Viewer.Snapshot().Session.File.Id);
        WaitFile(Viewer, FilePhase::Cancelled, "file cancellation not acknowledged locally");
        WaitFor(
            [&]
            {
                const auto State = Viewer.Snapshot().Session;
                return State.Generation == Generation && State.Phase == Phase::Streaming &&
                    State.File.Available && State.Video.Frames > FrameCount;
            },
            "file channel or video did not recover from cancellation", Viewer);
        std::ifstream Intact(Directory / "file-host-destination", std::ios::binary);
        if (std::string(std::istreambuf_iterator<char>(Intact), {}) != Content)
            throw std::runtime_error("cancellation changed the previous file");
        for (const auto& Entry : std::filesystem::directory_iterator(Directory))
        {
            if (Entry.path().extension() == L".partial")
                throw std::runtime_error("a cancelled partial file was left on disk");
        }
        std::cout << "Session-bound TLS file channel verified denial, Unicode offer, byte-exact transfer in "
                     "both directions, "
                     "completion receipt, cancellation cleanup, preservation of existing file and video "
                     "continuity.\n";
    }

    class Fixture
    {
    public:
        Fixture()
        {
            Path = std::filesystem::temp_directory_path() /
                ("LanRemote-remote-" + std::to_string(std::random_device{}()));
            if (!std::filesystem::create_directory(Path))
                throw std::runtime_error("test folder already exists");
        }

        ~Fixture()
        {
            std::error_code Ignored;
            std::filesystem::remove_all(Path, Ignored);
        }

        std::filesystem::path Path;
    };

    void CopyHubIdentities(const FeatureProbe& Feature, const std::filesystem::path& Path)
    {
        for (const auto* Name : {"host", "viewer"})
        {
            if (Feature.Mode == L"hub-unknown" && std::string_view(Name) == "viewer")
                continue;
            std::filesystem::create_directory(Path / Name);
            std::filesystem::copy_file(Feature.HubFixture / Name / "identity.bin",
                Path / Name / "identity.bin");
        }
    }

    void RunHubPairing(const FeatureProbe& Feature)
    {
        Fixture Files;
        CopyHubIdentities(Feature, Files.Path);
        const auto Ports = AvailablePorts();
        DesktopOptions Config{Ports.Control, Ports.Pairing, Loopback, true};
        Feature.Apply(Config, true);
        Config.Internet.RouteMode = RouteMode::Relay;
        std::atomic_uint ViewerUpdates{0};
        DesktopService Host(Files.Path / "host", "Test host", Config);
        Config.StateChanged = [&] { ++ViewerUpdates; };
        DesktopService Viewer(Files.Path / "viewer", "Test viewer", Config);
        Host.Listen(Loopback);
        WaitFor([&] { return Host.Snapshot().HubOnline; }, "pairing fixture listener did not register", Host);
        const auto Closed = [&]
        {
            const auto State = Host.Snapshot();
            return !State.Pairing && State.ShortPairingCode.empty() && !State.PublishingShortPairingCode &&
                State.PairUntil == Clock::time_point{};
        };
        const auto Publish = [&](std::chrono::seconds Ttl)
        {
            Host.StartPairing(Ttl, true, PairingFormat::NumericPreferred);
            WaitFor([&] { return !Host.Snapshot().ShortPairingCode.empty(); },
                "no eight-digit code published", Host);
            const auto State = Host.Snapshot();
            if (State.Pairing || State.PublishingShortPairingCode ||
                !ValidHubPairCode(State.ShortPairingCode))
                throw std::runtime_error("invalid short pairing state");
            return State.ShortPairingCode;
        };
        const auto Reject = [&](std::string Code, std::string_view Status, std::string_view Failure)
        {
            const auto Before = ViewerUpdates.load();
            const auto ExpectedUpdates = ValidHubPairCode(Code) ? 2u : 1u;
            Viewer.Pair(std::move(Code));
            WaitFor(
                [&]
                {
                    if (ViewerUpdates.load() < Before + ExpectedUpdates)
                        return false;
                    const auto State = Viewer.Snapshot();
                    return !State.Adding && State.Status == Status;
                },
                Failure, Viewer);
            if (Host.Snapshot().Confirmation)
                throw std::runtime_error("rejected code reached local confirmation");
        };
        const auto LegacyCode = [&](std::string_view Failure)
        {
            WaitFor([&] { return Host.Snapshot().Pairing.has_value(); }, Failure, Host);
            const auto State = Host.Snapshot();
            if (!State.ShortPairingCode.empty() || State.PublishingShortPairingCode ||
                State.Pairing->HubCertificate != Feature.Pin || !State.Pairing->Str().starts_with("LR2:"))
                throw std::runtime_error("invalid LR2 pairing state");
            return *State.Pairing;
        };
        std::string Redeemed;
        if (Feature.Mode == L"hub-pair-legacy")
        {
            Host.StartPairing(120s, true, PairingFormat::NumericPreferred);
            Viewer.Pair(LegacyCode("old relay did not fall back to LR2"));
        }
        else
        {
            constexpr std::string_view Refused = "relay pairing code or request rejected";
            Host.StartPairing(120s, true);
            (void)LegacyCode("default public pairing did not preserve LR2 on the new relay");
            Host.CancelPairing();
            WaitFor(Closed, "default LR2 pairing did not close", Host);
            Reject("1234567a", "invalid relay pairing code", "permitted a malformed numeric code");
            const auto Expired = Publish(1s);
            WaitFor(Closed, "short code did not expire", Host);
            Reject(Expired, Refused, "expired short code accepted");
            const auto Cancelled = Publish(120s);
            Host.CancelPairing();
            WaitFor(Closed, "short code did not cancel locally", Host);
            Reject(Cancelled, Refused, "cancelled short code accepted");
            const auto Switched = Publish(120s);
            auto OtherRelay = Config.Internet;
            OtherRelay.HubPort = AvailablePorts().Control;
            Host.ConfigureInternet(OtherRelay);
            WaitFor([&] { return Closed() && !Host.Snapshot().HubOnline; }, "relay change kept the old code",
                Host);
            Reject(Switched, Refused, "old relay retained its code after switching");
            Host.ConfigureInternet(Config.Internet);
            WaitFor([&] { return Host.Snapshot().HubOnline; },
                "fixture could not reconnect to the original relay", Host);
            Redeemed = Publish(120s);
            auto WrongPin = Config.Internet;
            (*WrongPin.HubCertificate)[0] ^= 0xff;
            Viewer.ConfigureInternet(WrongPin);
            Reject(Redeemed, "self-hosted TLS failed: verify the server certificate and device admission",
                "numeric pairing accepted a wrong relay pin");
            Viewer.ConfigureInternet(Config.Internet);

            asio::io_context Io;
            TlsContext Credentials(IdentityStore(Files.Path / "viewer").LoadOrCreate("Test viewer"), false);
            const Address Relay{Loopback.Address, static_cast<std::uint16_t>(Feature.Tls)};
            const auto DialLongPair = [&]() -> asio::awaitable<std::string>
            {
                auto Link = std::make_shared<HubLink>(Io.get_executor(), Credentials);
                co_await Link->Open(Loopback.Address, Relay, *Feature.Pin, 4s);
                co_await Link->Write("DIAL " + Hex(Host.Fingerprint()) + " pair", 4s);
                co_return co_await Link->Read(4s);
            };
            auto Result = asio::co_spawn(Io, DialLongPair(), asio::use_future);
            Io.run();
            if (Result.get() != "ERR denied" || Host.Snapshot().ShortPairingCode != Redeemed)
                throw std::runtime_error("numeric window accepted the legacy DIAL pair path");
            Viewer.Pair(Redeemed);
        }

        WaitFor([&] { return Host.Snapshot().Confirmation.has_value(); },
            "relay pairing omitted local confirmation", Host);
        const auto Pending = Host.Snapshot();
        if (!Pending.Confirmation || !Pending.Confirmation->Pairing ||
            Pending.Confirmation->Peer.Fingerprint != Viewer.Fingerprint() || !Pending.Peers.empty() ||
            !Viewer.Snapshot().Peers.empty() || !Closed())
            throw std::runtime_error(
                "pairing was not bound to a one-use token and authenticated local confirmation");
        Host.Confirm(Pending.Confirmation->Id, true);
        WaitFor([&] { return Viewer.Snapshot().Peers.size() == 1; },
            "pairing did not finish after local approval", Viewer);
        WaitFor([&] { return Host.Snapshot().Peers.size() == 1; }, "host did not persist the approved peer",
            Host);
        const auto HostPeer = Host.Snapshot().Peers.front();
        const auto ViewerPeer = Viewer.Snapshot().Peers.front();
        if (HostPeer.HubCertificate != Feature.Pin || ViewerPeer.HubCertificate != Feature.Pin ||
            ViewerPeer.Fingerprint != Host.Fingerprint() || HostPeer.Fingerprint != Viewer.Fingerprint())
            throw std::runtime_error("paired identities or relay pin were lost");
        if (!Redeemed.empty())
            Reject(Redeemed, "relay pairing code or request rejected", "short code could be reused");
        std::cout << (Redeemed.empty()
                             ? "LR2 fallback"
                             : "Eight-digit pairing, cancellation, expiry, relay change and replay rejection")
                  << " passed with local confirmation and pinned identities\n";
    }

    /** @brief 表示测试期望的接收端确认流程。 */
    enum class LocalConsent
    {
        /** @brief 接收端发布本机确认。 */
        Required,

        /** @brief 接收端直接进入协商。 */
        Skipped,
    };

    /**
 * @brief 经回环 TLS 发起新会话并验证接收端的授权响应。
 * @param Host 使用合成画面配置的安装版接收端，须保持有效至等待结束。
 * @param Wire 使用已配对证书的通道，须保持有效至等待结束。
 * @param Expected 期望的本机确认流程。
 * @return 等待结束时已收到预期拒绝，失败通过异常交付。
 */
    auto CheckLocalConsent(DesktopService& Host, ControlChannel& Wire, LocalConsent Expected)
        -> asio::awaitable<void>
    {
        co_await Wire.Handshake([Pin = Host.Fingerprint()](const Digest& Peer) { return Peer == Pin; }, 4s);
        co_await Wire.Write(Kind::Connect, MakeConnect({Compatible, std::nullopt}), 4s);
        auto Reply = co_await Wire.Read(4s);
        auto Reason = Rejection::Unavailable;
        if (Expected == LocalConsent::Required)
        {
            if (Reply.Kind != Kind::Pending)
            {
                throw std::runtime_error("the receiver bypassed required local confirmation");
            }
            WaitFor([&] { return Host.Snapshot().Confirmation.has_value(); },
                "local confirmation was not published", Host);
            const auto Confirmation = *Host.Snapshot().Confirmation;
            if (Confirmation.Pairing || Confirmation.Origin != ConnectionOrigin::Paired)
            {
                throw std::runtime_error("unexpected confirmation for a paired device");
            }
            Host.Confirm(Confirmation.Id, false);
            Reply = co_await Wire.Read(4s);
            Reason = Rejection::Declined;
        }
        if (Reply.Kind != Kind::Reject || Reply.Body != Bytes{static_cast<std::uint8_t>(Reason)})
        {
            throw std::runtime_error("the receiver returned an unexpected authorization response");
        }
        if (Expected == LocalConsent::Skipped &&
            Host.Snapshot().Status != "test fixture could not start the requested video format")
        {
            throw std::runtime_error("the receiver did not reach video setup after unattended authorization");
        }
        Wire.Close();
    }

    /** @brief 验证安装版接收端的无人值守开关和配对授权。 */
    void RunUnattendedAccess()
    {
        Fixture Files;
        const auto Ports = AvailablePorts();
        DesktopOptions Options{Ports.Control, Ports.Pairing, Loopback, true};
        Options.RequireLocalConsent = true;
        Options.ManagedReceiver = true;
        Options.TestRejectVideoStart = [](const VideoConfig&) { return true; };
        DesktopService Host(Files.Path / "host", "Unattended test host", std::move(Options));
        DesktopService Viewer(Files.Path / "viewer", "Unattended test controller",
            {Ports.Control, Ports.Pairing, Loopback, true});
        if (Host.UnattendedAccessEnabled() || Host.Snapshot().UnattendedAccessEnabled)
        {
            throw std::runtime_error("unattended access must default to disabled");
        }

        const auto SetUnattended = [&](bool Enabled)
        {
            Host.SetUnattendedAccess(Enabled);
            WaitFor(
                [&]
                {
                    return Host.UnattendedAccessEnabled() == Enabled &&
                        Host.Snapshot().UnattendedAccessEnabled == Enabled;
                },
                "unattended access setting was not published", Host);
        };
        SetUnattended(true);
        Host.Listen(Loopback);
        WaitFor([&] { return Host.Snapshot().Accepting; }, "unattended test host did not listen", Host);
        Host.StartPairing();
        WaitFor([&] { return Host.Snapshot().Pairing.has_value(); }, "interruption test pairing did not open", Host);
        Host.Interrupted();
        WaitFor([&] { return !Host.Snapshot().Pairing; }, "interruption kept an active pairing code", Host);
        if (!Host.Snapshot().LanListening || !Host.UnattendedAccessEnabled())
        {
            throw std::runtime_error("desktop interruption discarded the managed listener configuration");
        }
        Host.StartPairing();
        WaitFor([&] { return Host.Snapshot().Pairing.has_value(); }, "unattended test pairing did not open",
            Host);
        Viewer.Pair(*Host.Snapshot().Pairing);
        WaitFor([&] { return Host.Snapshot().Confirmation.has_value(); },
            "unattended access bypassed pairing", Host);
        const auto Pairing = *Host.Snapshot().Confirmation;
        if (!Pairing.Pairing || Pairing.Peer.Fingerprint != Viewer.Fingerprint() ||
            !Host.Snapshot().Peers.empty())
        {
            throw std::runtime_error(
                "first pairing did not require consent for the authenticating certificate");
        }
        Host.Confirm(Pairing.Id, true);
        WaitFor([&] { return Viewer.Snapshot().Peers.size() == 1; }, "unattended test pairing failed",
            Viewer);
        WaitFor([&] { return Host.Snapshot().Peers.size() == 1; }, "host did not store pairing", Host);

        TlsContext Client(IdentityStore(Files.Path / "viewer").LoadOrCreate("Unattended test controller"),
            false);
        const auto Attempt = [&](LocalConsent Expected)
        {
            asio::io_context Io;
            const auto Wire = std::make_shared<ControlChannel>(Io.get_executor(), Client, false);
            auto Done = asio::co_spawn(
                Io,
                [&]() -> asio::awaitable<void>
                {
                    co_await Wire->Connect(Loopback.Address, {Loopback.Address, Ports.Control}, 4s);
                    co_await CheckLocalConsent(Host, *Wire, Expected);
                },
                asio::use_future);
            Io.run();
            Done.get();
            WaitFor([&] { return Host.Snapshot().Session.Phase == Phase::Disconnected; },
                "test session did not close", Host);
        };
        const auto SetDirect = [&](bool Allow)
        {
            Host.SetDirect(Viewer.Fingerprint(), Allow);
            WaitFor([&] { return Host.Snapshot().Peers.front().Direct == Allow; },
                "peer permission was not published", Host);
        };

        Attempt(LocalConsent::Required);
        SetUnattended(false);
        SetDirect(true);
        Attempt(LocalConsent::Required);
        SetUnattended(true);
        Attempt(LocalConsent::Skipped);
        SetDirect(false);
        Attempt(LocalConsent::Required);
        SetDirect(true);
        SetUnattended(false);
        Attempt(LocalConsent::Required);
        // 遍历两项设置的组合，换序更新后得到相同结果，不能沿用上一次的授权。
        for (unsigned Bits = 0; Bits < 8; ++Bits)
        {
            const bool Unattended = (Bits & 1) != 0;
            const bool Direct = (Bits & 2) != 0;
            if (Bits & 4) SetDirect(Direct);
            SetUnattended(Unattended);
            if (!(Bits & 4)) SetDirect(Direct);
            Attempt(Unattended && Direct ? LocalConsent::Skipped : LocalConsent::Required);
        }
        std::cout << "Installed receiver unattended authorization passed\n";
    }

    class HostProcess
    {
    public:
        HostProcess(std::filesystem::path Directory, TestPorts Ports, bool CaptureDesktop,
            const FeatureProbe& Feature)
            : Path(std::move(Directory))
        {
            if (!Path.is_absolute() || !std::filesystem::is_directory(Path))
                throw std::runtime_error("the test host requires an existing isolated directory");
            std::wstring Executable(32768, L'\0');
            auto Size = GetModuleFileNameW(nullptr, Executable.data(), static_cast<DWORD>(Executable.size()));
            if (!Size || Size >= Executable.size())
                throw std::runtime_error("cannot locate test executable");
            Executable.resize(Size);
            auto Command = L"\"" + Executable + L"\" host \"" + Path.wstring() + L"\" " +
                std::to_wstring(Ports.Control) + L" " + std::to_wstring(Ports.Pairing);
            Command += Feature.Arguments();
            if (CaptureDesktop)
                Command += L" --desktop";
            STARTUPINFOW Startup{};
            Startup.cb = sizeof(Startup);
            PROCESS_INFORMATION Process{};
            if (!CreateProcessW(Executable.c_str(), Command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                    nullptr, nullptr, &Startup, &Process))
                throw std::runtime_error("could not start test host process");
            CloseHandle(Process.hThread);
            ProcessHandle = Process.hProcess;
            std::cout << "host process " << Process.dwProcessId << ", viewer process "
                      << GetCurrentProcessId() << '\n';
        }

        ~HostProcess()
        {
            Stop();
        }

        HANDLE Handle() const
        {
            return ProcessHandle;
        }

        DWORD Stop()
        {
            if (!ProcessHandle)
                return Exit;
            std::ofstream(Path / "stop").put('1');
            if (WaitForSingleObject(ProcessHandle, 7000) != WAIT_OBJECT_0)
            {
                TerminateProcess(ProcessHandle, 99);
                WaitForSingleObject(ProcessHandle, 2000);
            }
            GetExitCodeProcess(ProcessHandle, &Exit);
            CloseHandle(ProcessHandle);
            ProcessHandle = nullptr;
            return Exit;
        }

    private:
        std::filesystem::path Path;
        HANDLE ProcessHandle = nullptr;
        DWORD Exit = 1;
    };

    class FixtureExtension final : public DisplayExtension
    {
    public:
        FixtureExtension(const DisplayCommand& Request, std::filesystem::path TraceFile)
            : Info{0, {1920, 0, static_cast<int>(Request.Width), static_cast<int>(Request.Height)},
                  Request.Refresh, false, 80.f, 3, false, true},
              TraceFile(std::move(TraceFile))
        {
            Record("created");
        }

        ~FixtureExtension() override
        {
            if (Present)
                Record("released");
        }

        std::optional<DisplayInfo> Ready() override
        {
            return Active();
        }

        std::optional<DisplayInfo> Active() const override
        {
            return Present ? std::optional(Info) : std::nullopt;
        }

        bool Remove() override
        {
            if (Present)
                Record("removed");
            Present = false;
            return true;
        }

        bool IsPresent() const override
        {
            return Present;
        }

    private:
        void Record(const char* Action) const
        {
            std::ofstream(TraceFile, std::ios::app) << Action << ' ' << Info.Bounds.Width << 'x'
                                                    << Info.Bounds.Height << '@' << Info.Refresh << '\n';
        }

        DisplayInfo Info;
        std::filesystem::path TraceFile;
        bool Present = true;
    };

    bool ConsumeMarker(const std::filesystem::path& Path)
    {
        std::error_code Error;
        const bool Consumed = std::filesystem::remove(Path, Error);
        if (Error && Error.value() != ERROR_SHARING_VIOLATION)
        {
            throw std::filesystem::filesystem_error("remove test marker", Path, Error);
        }
        return Consumed;
    }

    void RunSasPolicy()
    {
        media::Initialize({});
        Fixture Files;
        const auto Ports = AvailablePorts();
        const auto HostId = IdentityStore(Files.Path / "host").LoadOrCreate("SAS host").Fingerprint;
        const auto ViewerId = IdentityStore(Files.Path / "viewer").LoadOrCreate("SAS controller").Fingerprint;
        const Address Endpoint{Loopback.Address, Ports.Control};
        TrustStore(Files.Path / "host" / "trust.bin").Save(
            std::array{Peer{ViewerId, "SAS controller", Endpoint, true}});
        TrustStore(Files.Path / "viewer" / "trust.bin").Save(
            std::array{Peer{HostId, "SAS host", Endpoint}});
        std::atomic<unsigned> Requests{};
        DesktopOptions HostOptions{Ports.Control, Ports.Pairing, Loopback, true};
        HostOptions.ManagedReceiver = true;
        HostOptions.SecureDesktop = true;
        HostOptions.SendSas = [&Requests] { ++Requests; };
        DesktopService Host(Files.Path / "host", "SAS host", std::move(HostOptions));
        DesktopService Viewer(Files.Path / "viewer", "SAS controller", {Ports.Control, Ports.Pairing, Loopback, true});
        Host.SetUnattendedAccess(true);
        Host.Listen(Loopback);
        WaitFor([&] { return Host.Snapshot().LanListening; }, "SAS fixture listener unavailable", Host);
        Viewer.Connect(HostId, Endpoint, AutomaticVideo, nullptr);
        WaitFor([&] { return Viewer.Snapshot().Session.Phase == Phase::Streaming; },
            "SAS fixture did not stream", Viewer);
        const auto Session = Viewer.Snapshot().Session;
        if (!Session.SasAvailable)
        {
            throw std::runtime_error("authorized secure desktop did not advertise SAS");
        }
        Viewer.SendSas(Session.Generation + 1);
        std::this_thread::sleep_for(300ms);
        if (Requests != 0)
        {
            throw std::runtime_error("SAS accepted a stale session generation");
        }
        Viewer.SendSas(Session.Generation);
        WaitFor([&] { return Requests == 1; }, "authorized SAS request did not reach the host", Host);
        Host.AllowSecureDesktop(false);
        WaitFor([&] { return Host.Snapshot().Session.Phase == Phase::Disconnected; },
            "disabling secure desktop left a live authorized session", Host);
    }

    void RunHost(const std::filesystem::path& Path, TestPorts Ports, bool CaptureDesktop,
        const FeatureProbe& Feature)
    {
        if ((Feature.Extensions() || Feature.VideoRollback() || Feature.Motion() || Feature.OffscreenRates()) &&
            CaptureDesktop)
            throw std::runtime_error("this fixture requires synthetic capture");
        struct InputTrace
        {
            std::mutex Mutex;
            std::vector<std::pair<Input, std::int64_t>> Samples;
        };
        const auto Measurements = Feature.Performance() || Feature.Motion() ? std::make_shared<InputTrace>() : nullptr;
        if (Measurements)
        {
            Measurements->Samples.reserve(512);
        }
        DesktopOptions Config{Ports.Control, Ports.Pairing, Loopback, !CaptureDesktop,
            [Path, Measurements](Input Event)
            {
                if (Measurements && Event.Kind == InputKind::Move)
                {
                    const auto Tick = perf::Ticks();
                    std::scoped_lock Guard(Measurements->Mutex);
                    Measurements->Samples.emplace_back(Event, Tick);
                    return;
                }
                std::ofstream Log(Path / "input.log", std::ios::app);
                Log << static_cast<unsigned>(Event.Kind) << ' ' << Event.A << ' ' << Event.B << '\n';
            },
            [Path]
            {
                const auto Consumed = ConsumeMarker(Path / "cut-link");
                if (Consumed)
                    std::ofstream(Path / "link-cut").put('1');
                return Consumed;
            }};
        Feature.Apply(Config, true);
        if (Feature.Extensions())
        {
            Config.TestCreateDisplay = [Trace = Path / "extensions.log"](
                                           const DisplayCommand& Request) -> std::unique_ptr<DisplayExtension>
            {
                if (Request.Width == 2560)
                    return {};
                return std::make_unique<FixtureExtension>(Request, Trace);
            };
        }
        if (Feature.VideoRollback())
        {
            Config.TestRejectVideoStart = [Trace = Path / "video-start-failed"](const VideoConfig& Video)
            {
                if (Video.JitterMs != RejectedVideoJitter)
                    return false;
                std::ofstream(Trace).put('1');
                return true;
            };
        }
        if (Feature.Workspace())
            UseTestClipboard(Config, Path, true);
        DesktopService Host(Path / "host", "Test host", std::move(Config));
        Host.Listen(Loopback);
        WaitFor([&] { return Host.Snapshot().Accepting; }, "host control listener did not start", Host);
        if (Feature.Mode == L"hub-tls" && Host.Snapshot().LanListening)
            throw std::runtime_error("relay-only receiving opened a direct LAN listener");
        if (Feature.Hub())
            WaitFor([&] { return Host.Snapshot().HubOnline; }, "host did not register with the hub", Host,
                20s);
        Host.StartPairing(60s, Feature.Wan());
        WaitFor([&] { return Host.Snapshot().Pairing.has_value(); }, "host pairing listener did not start",
            Host);
        {
            std::ofstream Token(Path / "pairing.tmp");
            Token << Host.Snapshot().Pairing->Str();
        }
        std::filesystem::rename(Path / "pairing.tmp", Path / "pairing");
        const auto Deadline = Clock::now() +
            (Feature.Soak()                   ? 1850s
                    : Feature.QualityMatrix() ? 180s
                    : Feature.Mode.empty()    ? 65s
                                              : 105s);
        std::string LastStatus;
        while (Clock::now() < Deadline && !std::filesystem::exists(Path / "stop"))
        {
            if (Measurements && ConsumeMarker(Path / "collect-motion"))
            {
                // 计时区间结束后批量导出，避免逐条打开日志干扰下一次输入。
                decltype(Measurements->Samples) Samples;
                {
                    std::scoped_lock Guard(Measurements->Mutex);
                    Samples.swap(Measurements->Samples);
                }
                std::ofstream Log(Path / "motion.tmp");
                for (const auto& [Event, At] : Samples)
                {
                    Log << Event.A << ' ' << Event.B << ' ' << At << '\n';
                }
                Log.close();
                if (!Log)
                {
                    throw std::runtime_error("cannot write input samples");
                }
                std::filesystem::rename(Path / "motion.tmp", Path / "motion.log");
            }
            const auto State = Host.Snapshot();
            if (!State.Status.empty() && State.Status != LastStatus)
            {
                LastStatus = State.Status;
                std::ofstream(Path / "host-status", std::ios::app) << LastStatus << '\n';
            }
            if (State.Confirmation)
            {
                if (Feature.ProtectedReceiver() && !State.Confirmation->Pairing)
                    std::ofstream(Path / "protected-confirmation").put('1');
                Host.Confirm(State.Confirmation->Id, true);
            }
            if ((CaptureDesktop || Feature.Performance() || Feature.ProtectedReceiver() || Feature.Soak()) &&
                !State.Peers.empty())
            {
                const auto& Peer = State.Peers.front();
                if (!Peer.Direct)
                    Host.SetDirect(Peer.Fingerprint, true);
                else if (!std::filesystem::exists(Path / "direct"))
                    std::ofstream(Path / "direct").put('1');
            }
            if (State.Session.Phase == Phase::Streaming && !std::filesystem::exists(Path / "streaming"))
            {
                std::ofstream(Path / "streaming").put('1');
            }
            if (Feature.Workspace() && State.Session.Phase == Phase::Streaming)
            {
                if (ConsumeMarker(Path / "grant-clipboard"))
                    Host.AllowClipboard(true, State.Session.Generation);
                if (State.Session.ClipboardAllowed && !std::filesystem::exists(Path / "clipboard-granted"))
                {
                    std::ofstream(Path / "clipboard-granted").put('1');
                }
            }
            if (Feature.Files() && State.Session.Phase == Phase::Streaming)
            {
                if (State.Session.File.Available && std::filesystem::remove(Path / "send-host-file"))
                {
                    Host.OfferFile(Path / "file-reverse-source", State.Session.Generation);
                }
                if (State.Session.File.Phase == FilePhase::Incoming)
                {
                    const bool Approve = std::filesystem::remove(Path / "approve-next-file");
                    Host.ApproveFile(Approve ? std::optional(Path / "file-host-destination") : std::nullopt,
                        State.Session.Generation, State.Session.File.Id);
                }
            }
            if (CaptureDesktop && State.Session.SendFps > 0 && !std::filesystem::exists(Path / "capture.txt"))
            {
                std::ofstream Capture(Path / "capture.txt");
                Capture << "sender: " << State.Session.Encoder << '\n'
                        << "sender D3D device: " << State.Session.Video.Device << '\n'
                        << "encoder input caps: " << State.Session.Video.Caps << '\n'
                        << "sample encoded fps: " << State.Session.SendFps << '\n';
            }
            if (!State.Peers.empty() && ConsumeMarker(Path / "revoke"))
                Host.Revoke(State.Peers.front().Fingerprint);
            if (State.Peers.empty() && State.Session.Phase == Phase::Disconnected &&
                std::filesystem::exists(Path / "streaming"))
            {
                std::ofstream(Path / "revoked").put('1');
            }
            std::this_thread::sleep_for(20ms);
        }
        if (!std::filesystem::exists(Path / "stop"))
            throw std::runtime_error("test host exceeded its deadline");
    }

    void VerifyInitialWindowSizing()
    {
        for (const auto Launch : {SessionLaunch::Window, SessionLaunch::Fullscreen})
        {
            SessionWindow Session({});
            Session.SetPreferences({Launch});
            Session.Create(L"LanRemote · Initial size verification");
            const auto Video = static_cast<HWND>(Session.VideoHandle());
            const auto Window = GetParent(Video);
            SessionTools Tools;
            const auto Side = MulDiv(Launch == SessionLaunch::Window ? 510 : 1400,
                static_cast<int>(GetDpiForWindow(Window)), 96);
            Tools.SourceWidth = Side;
            Tools.SourceHeight = Side;
            Session.Update(L"Remote desktop", 480, 480, true, false, Tools);
            if (Launch == SessionLaunch::Fullscreen)
            {
                const auto Style = GetWindowLongPtrW(Window, GWL_STYLE);
                if (!(Style & WS_POPUP))
                    throw std::runtime_error("fullscreen launch was not honored");
                SendMessageW(Video, WM_KEYDOWN, VK_F11, 0);
                SendMessageW(Video, WM_KEYUP, VK_F11, 0);
            }
            RECT Area{};
            GetClientRect(Video, &Area);
            MONITORINFO Monitor{sizeof(Monitor)};
            RECT Outer{};
            GetMonitorInfoW(MonitorFromWindow(Window, MONITOR_DEFAULTTONEAREST), &Monitor);
            GetWindowRect(Window, &Outer);
            if (Area.right != Area.bottom || Area.right > Side || Outer.left < Monitor.rcWork.left ||
                Outer.top < Monitor.rcWork.top || Outer.right > Monitor.rcWork.right ||
                Outer.bottom > Monitor.rcWork.bottom)
            {
                throw std::runtime_error("initial video size did not respect the source and work area");
            }
            const auto FrameHeight = Outer.bottom - Outer.top - Area.bottom;
            const auto FrameWidth = Outer.right - Outer.left - Area.right;
            const auto Available = std::min(Monitor.rcWork.bottom - Monitor.rcWork.top - FrameHeight,
                Monitor.rcWork.right - Monitor.rcWork.left - FrameWidth);
            if (Area.right != std::min<long>(Side, Available))
                throw std::runtime_error("initial window did not use the available pixels");
            Tools.SourceWidth = Tools.SourceHeight = Side * 4;
            Session.Update(L"Other size", 256, 256, true, false, Tools);
            RECT After{};
            GetWindowRect(Window, &After);
            if (!EqualRect(&Outer, &After))
                throw std::runtime_error("video change resized the window");
            std::cout << "initial " << (Launch == SessionLaunch::Window ? "window" : "after fullscreen")
                      << ' ' << Area.right << 'x' << Area.bottom << " for source " << Side << 'x' << Side
                      << '\n';
        }
        SessionWindow Session({});
        Session.Create(L"LanRemote · Resized before connection");
        const auto Video = static_cast<HWND>(Session.VideoHandle());
        const auto Window = GetParent(Video);
        SendMessageW(Window, WM_ENTERSIZEMOVE, 0, 0);
        SetWindowPos(Window, nullptr, 0, 0, 900, 630, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        SendMessageW(Window, WM_EXITSIZEMOVE, 0, 0);
        RECT Before{}, After{};
        GetWindowRect(Window, &Before);
        SessionTools Tools;
        Tools.SourceWidth = 3840;
        Tools.SourceHeight = 2160;
        Session.Update(L"Remote desktop", 1920, 1080, true, false, Tools);
        GetWindowRect(Window, &After);
        if (!EqualRect(&Before, &After))
            throw std::runtime_error("initial negotiation overrode a user-resized window");
    }

    void VerifySessionWindow(SessionWindow& Session, std::vector<Input>& Input, unsigned VideoWidth,
        unsigned VideoHeight)
    {
        const auto Video = static_cast<HWND>(Session.VideoHandle());
        const auto Window = GetParent(Video);
        const auto Dpi = GetDpiForWindow(Window);
        const auto Dip = [Dpi](int Value) { return MulDiv(Value, static_cast<int>(Dpi), 96); };
        const auto Panel = GetDlgItem(Window, 115);
        const auto Dock = GetDlgItem(Window, 103);
        const auto Report = GetDlgItem(Panel, 109);
        const auto Press = [](HWND Button) { SendMessageW(Button, BM_CLICK, 0, 0); };
        const auto Bounds = [](HWND Target)
        {
            RECT Area{};
            GetWindowRect(Target, &Area);
            return Area;
        };
        Session.Activate();
        for (const int Width : {1000, 500})
        {
            SetWindowPos(Window, nullptr, 0, 0, Dip(Width), Dip(465), SWP_NOMOVE | SWP_NOZORDER);
            const auto Before = Bounds(Video);
            Input.clear();
            SendMessageW(Video, WM_KEYDOWN, 'A', 0x001e0001);
            Press(Dock);
            if (!IsWindowVisible(Panel) || !IsChild(Panel, GetFocus()) || Input.size() != 2 ||
                Input[0].Kind != InputKind::Key || Input[1].Kind != InputKind::Release)
            {
                throw std::runtime_error(
                    "opening the panel did not take local focus and release the remote key");
            }
            SendMessageW(Video, WM_KEYDOWN, 'B', 0x00300001);
            if (Input.size() != 2)
                throw std::runtime_error("the panel forwarded a key to the remote desktop");
            const auto After = Bounds(Video);
            const auto Overlay = Bounds(Panel);
            if (!EqualRect(&Before, &After) || Overlay.left < Before.left || Overlay.right > Before.right ||
                Overlay.top < Before.top || Overlay.bottom > Before.bottom)
            {
                throw std::runtime_error("session controls moved the video or exceeded its bounds");
            }
            Press(GetDlgItem(Panel, 101));
            if (!IsWindowVisible(GetDlgItem(Panel, 165)) || !IsWindowVisible(GetDlgItem(Panel, 167)) ||
                !IsWindowVisible(GetDlgItem(Panel, 171)))
                throw std::runtime_error("frame rate and bitrate are missing from the quality submenu");
            Press(GetDlgItem(Panel, 117));
            const auto Tool = GetDlgItem(Panel, 121);
            const auto Main = GetDlgItem(Panel, 101);
            if (!IsWindowVisible(Tool) || !IsWindowVisible(Main) || Bounds(Tool).left < Bounds(Main).right)
                throw std::runtime_error("operation controls did not open to the right of the main menu");
            const auto WindowRow = GetDlgItem(Panel, 148);
            const auto SoundRow = GetDlgItem(Panel, 119);
            const auto Fit = GetDlgItem(Panel, 152);
            const auto Mute = GetDlgItem(Panel, 151);
            Press(WindowRow);
            const auto WindowArea = Bounds(WindowRow);
            const auto SoundArea = Bounds(SoundRow);
            const auto AimX = (SoundArea.right - SoundArea.left) * 3 / 4;
            const auto AimY = (SoundArea.bottom - SoundArea.top) / 2;
            SendMessageW(WindowRow, WM_MOUSEMOVE, 0,
                MAKELPARAM(Dip(12), (WindowArea.bottom - WindowArea.top) / 2));
            SendMessageW(SoundRow, WM_MOUSEMOVE, 0, MAKELPARAM(AimX, AimY));
            if (!IsWindowVisible(Fit) || IsWindowVisible(Mute))
                throw std::runtime_error("moving diagonally toward the submenu changed the active row");
            SendMessageW(SoundRow, WM_MOUSEMOVE, 0, MAKELPARAM(AimX, AimY + Dip(2)));
            if (!IsWindowVisible(Mute))
                throw std::runtime_error("moving along a different menu row did not switch the submenu");
            Press(GetDlgItem(Panel, 117));
            Press(GetDlgItem(Panel, 102));
            if (!IsWindowVisible(Report) || GetFocus() != Report || GetWindowTextLengthW(Report) == 0)
                throw std::runtime_error("connection details did not open or take local focus");
            SendMessageW(Report, WM_KEYDOWN, VK_ESCAPE, 0);
            SendMessageW(Video, WM_KEYUP, VK_ESCAPE, 0);
            if (IsWindowVisible(Panel) || GetFocus() != Video)
                throw std::runtime_error("Escape did not return focus to the remote video");
        }
        Input.clear();
        RECT VideoClient{};
        GetClientRect(Video, &VideoClient);
        const auto Viewport =
            FitVideo({0, 0, VideoClient.right, VideoClient.bottom}, VideoWidth, VideoHeight);
        const int X = Viewport.X + Viewport.Width / 3, Y = Viewport.Y + Viewport.Height / 3;
        const auto Position = Viewport.Map(X, Y).value();
        const auto ClickPoint = MAKELPARAM(X, Y);
        SendMessageW(Video, WM_LBUTTONDOWN, MK_LBUTTON, ClickPoint);
        SendMessageW(Video, WM_LBUTTONUP, 0, ClickPoint);
        SendMessageW(Video, WM_LBUTTONDBLCLK, MK_LBUTTON, ClickPoint);
        SendMessageW(Video, WM_LBUTTONUP, 0, ClickPoint);
        std::erase_if(Input, [](const auto& Event) { return Event.Kind == InputKind::CaptureCursor; });
        if (Input.size() != 8)
            throw std::runtime_error("the video did not forward both clicks after closing the panel");
        for (std::size_t Edge = 0; Edge < 4; ++Edge)
        {
            const auto& Move = Input[2 * Edge];
            const auto& Button = Input[2 * Edge + 1];
            if (Move.Kind != InputKind::Move || Move.A != Position[0] || Move.B != Position[1] ||
                Button.Kind != InputKind::Button || Button.A != 1 || Button.B != (Edge % 2 == 0))
                throw std::runtime_error("double-click coordinates or button edges were out of order");
        }
        Input.clear();
        POINT WheelPoint{X, Y};
        if (!ClientToScreen(Video, &WheelPoint))
            throw std::runtime_error("could not locate the wheel over the video");
        POINT OutsideVideo{X, -1};
        if (!ClientToScreen(Video, &OutsideVideo))
            throw std::runtime_error("could not locate the wheel outside the video");
        SendMessageW(Window, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA),
            MAKELPARAM(OutsideVideo.x, OutsideVideo.y));
        if (!Input.empty())
            throw std::runtime_error("the window forwarded a wheel outside the remote video");
        const auto WheelPosition = MAKELPARAM(WheelPoint.x, WheelPoint.y);
        constexpr auto Backward = static_cast<std::uint16_t>(-WHEEL_DELTA);
        SendMessageW(Window, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), WheelPosition);
        SendMessageW(Window, WM_MOUSEHWHEEL, MAKEWPARAM(0, Backward), WheelPosition);
        if (Input.size() != 4)
            throw std::runtime_error("the session window dropped a wheel event over the video");
        for (std::size_t Index = 0; Index < 2; ++Index)
        {
            const auto& Move = Input[2 * Index];
            const auto& Wheel = Input[2 * Index + 1];
            if (Move.Kind != InputKind::Move || Move.A != Position[0] || Move.B != Position[1] ||
                Wheel.Kind != InputKind::Wheel || Wheel.A != (Index ? Backward : WHEEL_DELTA) ||
                Wheel.B != Index)
                throw std::runtime_error("the wheel position, delta or axis was forwarded incorrectly");
        }
        Input.clear();
        SendMessageW(Video, WM_KEYDOWN, 'A', 0x001e0001);
        Session.SetExternalPanel(true, false);
        SendMessageW(Video, WM_KEYDOWN, 'B', 0x00300001);
        if (!IsWindowEnabled(Window) || Input.size() != 2 || Input.back().Kind != InputKind::Release)
            throw std::runtime_error("an owned tool disabled its frame or forwarded input");
        Session.SetExternalPanel(false, true);
        SetFocus(Window);
        SendMessageW(Video, WM_KEYDOWN, 'B', 0x00300001);
        SendMessageW(Video, WM_KEYUP, 'B', 0xc0300001);
        if (GetFocus() != Video || Input.size() != 4)
            throw std::runtime_error("closing an owned tool did not restore video input");

        SendMessageW(Video, WM_KEYDOWN, VK_F11, 0);
        SendMessageW(Video, WM_KEYUP, VK_F11, 0);
        if (!(GetWindowLongPtrW(Window, GWL_STYLE) & WS_POPUP) || IsWindowVisible(Dock))
            throw std::runtime_error("fullscreen did not hide the control entry");
        RECT Area{};
        GetClientRect(Video, &Area);
        SendMessageW(Video, WM_MOUSEMOVE, 0, MAKELPARAM(Area.right / 2, Dip(2)));
        if (!IsWindowVisible(Dock) || GetFocus() != Video)
            throw std::runtime_error("fullscreen control entry did not reveal without stealing focus");
        const auto Full = Bounds(Video);
        Press(Dock);
        const auto WithPanel = Bounds(Video);
        if (!IsWindowVisible(Panel) || !EqualRect(&Full, &WithPanel))
            throw std::runtime_error("fullscreen panel changed the video rectangle");
        SendMessageW(GetFocus(), WM_KEYDOWN, VK_F11, 0);
        SendMessageW(Video, WM_KEYUP, VK_F11, 0);
        if (!(GetWindowLongPtrW(Window, GWL_STYLE) & WS_CAPTION) || IsWindowVisible(Panel))
            throw std::runtime_error("F11 did not restore the window and dismiss local controls");
        Press(Dock);
        Session.Update(L"连接已结束", 0, 0, false, true);
        if (IsWindowVisible(Panel) || IsWindowVisible(Video) || !IsWindowVisible(GetDlgItem(Window, 110)))
            throw std::runtime_error("disconnect did not remove the panel and show the retry state");
        std::cout
            << "Session controls verified at DPI " << Dpi
            << " with unchanged video bounds, local input release, 500 DIP layout, fullscreen, and retry\n";
    }

    SessionInfo VerifyExtensionLifecycle(DesktopService& Viewer, const std::filesystem::path& Path)
    {
        constexpr unsigned ExtensionId = 3;
        const auto Submit =
            [&](DisplayCommand Command, DisplayStatus Status, unsigned ExpectedId)
        {
            const auto Before = Viewer.Snapshot().Session;
            // 仅移除当前观看的扩展屏需要重建画面。并行创建、拒绝和后台删除不能中断主流。
            const bool Restarts = Command.Action == DisplayAction::Remove && Before.Display == ExtensionId;
            const auto ExpectedDisplay = Restarts ? 1u : Before.Display;
            Viewer.ManageDisplay(Command, Before.Generation);
            WaitFor(
                [&]
                {
                    const auto Current = Viewer.Snapshot().Session;
                    return (Restarts ? Current.Generation > Before.Generation
                                     : Current.Generation == Before.Generation) &&
                        Current.ControlConnections == Before.ControlConnections &&
                        Current.Display == ExpectedDisplay && Current.Phase == Phase::Streaming &&
                        Current.VideoTransition.empty() && Current.DisplayDevices &&
                        Current.DisplayDevices->Status == Status &&
                        Current.DisplayDevices->OwnedId == ExpectedId && !Current.DisplayCommandPending &&
                        Current.Video.Frames > (Restarts ? 0 : Before.Video.Frames);
                },
                "extension operation did not preserve authorization and restore the selected display",
                Viewer);
            return Viewer.Snapshot().Session;
        };
        const auto Select = [&](unsigned Id, unsigned Width, unsigned Height)
        {
            const auto Generation = Viewer.Snapshot().Session.Generation;
            Viewer.SelectDisplay(Id, Generation);
            WaitFor(
                [&]
                {
                    const auto Current = Viewer.Snapshot().Session;
                    return Current.Generation != Generation && Current.Phase == Phase::Streaming &&
                        Current.Display == Id && Current.SourceWidth == Width &&
                        Current.SourceHeight == Height && Current.Video.Frames > 0 &&
                        Current.VideoChangeMs.has_value();
                },
                "extension source did not produce the expected frames", Viewer);
        };
        const auto Rejected =
            Submit({DisplayAction::Create, 2560, 1440, 60}, DisplayStatus::ModeRejected, 0);
        if (Rejected.ExtensionAttempts.size() != 1 || Rejected.ExtensionAttempts.front().Confirmed ||
            Rejected.ExtensionAttempts.front().Mode.Width != 2560 || Rejected.Displays.size() != 2)
            throw std::runtime_error(
                "the rejected preset changed the existing display list or lost its result");
        const auto Created =
            Submit({DisplayAction::Create, 3840, 2160, 60}, DisplayStatus::Available, ExtensionId);
        if (Created.Displays.size() != 3 || Created.ExtensionAttempts.size() != 2 ||
            !Created.ExtensionAttempts.back().Confirmed ||
            Created.ExtensionAttempts.back().Mode.Width != 3840)
            throw std::runtime_error("the confirmed extension was not added as a distinct display");
        Viewer.OpenDisplayStream(2, nullptr, Created.Generation);
        WaitFor(
            [&]
            {
                const auto Current = Viewer.Snapshot().Session;
                const auto Stream = std::ranges::find(Current.DisplayStreams, 2, &DisplayStreamInfo::Id);
                return Current.Generation == Created.Generation &&
                    Current.Video.Frames > Created.Video.Frames && Stream != Current.DisplayStreams.end() &&
                    Stream->Video.Frames > 1 && Stream->Video.Width < Stream->Video.Height;
            },
            "primary and detached portrait display did not produce independent video", Viewer);
        Viewer.CloseDisplayStream(2);
        WaitFor([&] { return Viewer.Snapshot().Session.DisplayStreams.empty(); },
            "closing the detached stream did not release it", Viewer);
        std::cout << "The primary stream and detached portrait stream delivered frames concurrently.\n";
        Select(ExtensionId, 3840, 2160);
        Select(1, 1920, 1080);
        const auto Removed = Submit({DisplayAction::Remove}, DisplayStatus::Available, 0);
        if (Removed.Displays.size() != 2 || Removed.ExtensionAttempts.size() != 2 ||
            Read(Path / "extensions.log") != "created 3840x2160@60\nremoved 3840x2160@60\n")
            throw std::runtime_error("explicit removal did not target the single owned extension");
        std::cout << "Fixture refused QHD, confirmed 4K, streamed the owned target and deleted it after "
                     "returning to primary.\n";

        const auto Portrait = [&]
        {
            Submit({DisplayAction::Create, 1080, 1920, 30}, DisplayStatus::Available, ExtensionId);
            Select(ExtensionId, 1080, 1920);
        };
        Portrait();
        const auto Restored = Submit({DisplayAction::Remove, 0, 0, 0, ExtensionId}, DisplayStatus::Available, 0);
        if (Restored.Displays.size() != 2 || Restored.SourceWidth != 1920 || Restored.SourceHeight != 1080)
            throw std::runtime_error("removing the live extension did not return to the primary source");
        Portrait();
        return Viewer.Snapshot().Session;
    }

    void VerifyQualityMatrix(DesktopService& Viewer, const SessionInfo& First, VideoConfig Quality,
        bool Rates, bool CaptureDesktop, const std::function<bool()>& Streaming)
    {
        if (!First.SourceWidth || !First.SourceHeight || !First.SourceRefresh)
            throw std::runtime_error("source dimensions and refresh were not negotiated");
        if (!CaptureDesktop &&
            (First.Display != 2 || First.SourceWidth != 3840 || First.SourceHeight != 2160))
            throw std::runtime_error(
                "the physical test display was not selected ahead of the virtual primary");
        std::cout << "source=" << First.SourceWidth << 'x' << First.SourceHeight << '@' << First.SourceRefresh
                  << " generation=" << First.Generation << '\n';
        const auto CurrentSession = [&]
        {
            Streaming();
            auto Session = Viewer.Snapshot().Session;
            if (Session.Generation != First.Generation || Session.Phase != Phase::Streaming)
                throw std::runtime_error("video format change interrupted the authenticated session");
            return Session;
        };
        const auto Observe = [&](std::string_view Label, QualityPolicy Policy)
        {
            const auto Format =
                FitStreamToSource({Quality.MaxWidth, Quality.MaxHeight, Quality.Fps, Quality.Kbps},
                    First.SourceWidth, First.SourceHeight);
            const auto Before = CurrentSession();
            Viewer.ChangeQuality(Quality, First.Generation, Policy);
            WaitFor(
                [&]
                {
                    const auto Current = CurrentSession();
                    if (!Current.QualityFallback.empty())
                        throw std::runtime_error(Current.QualityFallback);
                    return Current.TargetFps == std::min(Quality.Fps, First.SourceRefresh) &&
                        Current.ConfiguredVideo.MaxWidth == Quality.MaxWidth &&
                        Current.ConfiguredVideo.MaxHeight == Quality.MaxHeight &&
                        Current.ConfiguredVideo.Fps == Quality.Fps &&
                        Current.ConfiguredPolicy.SizeMode == Policy.SizeMode &&
                        Current.Video.Width == Format.Width && Current.Video.Height == Format.Height &&
                        Current.Video.Frames >= Before.Video.Frames + 3 && Current.VideoTransition.empty();
                },
                "no new frames at the requested format", Viewer, 9s);
            const auto Settled = Clock::now() + 1300ms;
            WaitFor(
                [&]
                {
                    return CurrentSession().Capture.Frames > Before.Capture.Frames && Clock::now() >= Settled;
                },
                "capture counters did not advance", Viewer, 6s);
            const auto Start = CurrentSession();
            const auto Started = Clock::now();
            WaitFor([&]
                { return CurrentSession().Video.Width == Format.Width && Clock::now() - Started >= 3s; },
                "video format did not remain stable", Viewer, 5s);
            const auto Finish = CurrentSession();
            const auto Seconds = std::chrono::duration<double>(Clock::now() - Started).count();
            const auto Frames = Finish.Video.Frames - Start.Video.Frames;
            std::cout << Label << " requested=" << Quality.MaxWidth << 'x' << Quality.MaxHeight << '@'
                      << Quality.Fps << " capture=" << Finish.Capture.Width << 'x' << Finish.Capture.Height
                      << " decoded=" << Finish.Video.Width << 'x' << Finish.Video.Height << '@'
                      << Finish.TargetFps << " capture_fps=" << Finish.Capture.Fps
                      << " receive_fps=" << Frames / Seconds
                      << " render_dropped=" << Finish.Video.Dropped - Start.Video.Dropped
                      << " rtp_kbps=" << (Finish.Video.RtpBytes - Start.Video.RtpBytes) / Seconds * .008
                      << " apply_ms=" << Finish.VideoChangeMs.value_or(-1) << " sample_s=" << Seconds
                      << std::endl;
            if (!Frames)
                throw std::runtime_error("the video stopped after the format change");
            if (!CaptureDesktop && Frames / Seconds < Finish.TargetFps * .9)
                throw std::runtime_error("synthetic pattern did not sustain the requested frame rate");
        };
        if (Rates)
        {
            for (const unsigned Rate : {15, 24, 25, 30, 50, 60, 90, 120, 144, 165, 180, 200, 240, 30})
            {
                if (Rate > First.SourceRefresh)
                    continue;
                Quality.Fps = Rate;
                Observe("rate", FixedQuality);
            }
            if (First.SourceRefresh < 240)
            {
                const auto Before = CurrentSession();
                Quality.Fps = 240;
                Viewer.ChangeQuality(Quality, First.Generation, FixedQuality);
                WaitFor(
                    [&]
                    {
                        const auto Current = CurrentSession();
                        return Current.QualityFallback.find("刷新率") != std::string::npos &&
                            Current.TargetFps == Before.TargetFps &&
                            Current.Video.Frames > Before.Video.Frames;
                    },
                    "an unsupported frame rate was not rejected on the live session", Viewer, 8s);
                std::cout << "240 fps refused at " << First.SourceRefresh << " Hz; previous video kept\n";
            }
        }
        else
        {
            struct SizeCase
            {
                std::string_view Label;
                unsigned Width, Height;
                VideoSizeMode Mode = VideoSizeMode::Fixed;
            };

            const SizeCase Cases[]{{"720p", 1280, 720}, {"1080p", 1920, 1080}, {"QHD", 2560, 1440},
                {"4K", 3840, 2160}, {"custom", 1600, 1000},
                {"source", First.SourceWidth & ~1u, First.SourceHeight & ~1u, VideoSizeMode::Source},
                {"back-to-1080p", 1920, 1080}};
            for (const auto& Case : Cases)
            {
                Quality.MaxWidth = Case.Width;
                Quality.MaxHeight = Case.Height;
                auto Policy = FixedQuality;
                Policy.SizeMode = Case.Mode;
                Observe(Case.Label, Policy);
            }
        }
    }

    void RunViewer(bool CaptureDesktop, unsigned Av1Rate, bool CheckNativeDisplay, bool PresentAv1,
        const FeatureProbe& Feature)
    {
        if ((Feature.Extensions() || Feature.VideoRollback() || Feature.Motion() || Feature.OffscreenRates()) &&
            CaptureDesktop)
            throw std::runtime_error("this fixture requires synthetic capture");
        if (CheckNativeDisplay)
        {
            const auto Screen = PrimaryScreen();
            if (Screen.Width == 7680 && Screen.Height == 4320)
                throw std::runtime_error("the native-display rejection probe requires a non-8K desktop");
        }
        if (Feature.Mode == L"virtual-missing" && VirtualDisplayAvailable())
            throw std::runtime_error("requires an absent driver for this probe");
        Fixture Files;
        if (Feature.Hub())
            CopyHubIdentities(Feature, Files.Path);
        const auto Ports = AvailablePorts();
        HostProcess Host(Files.Path, Ports, CaptureDesktop, Feature);
        // 主控的 TestPattern 会禁用快速输入协商。被控端仍强制合成采集，仅记录移动。
        DesktopOptions Config{Ports.Control, Ports.Pairing, Loopback, !Feature.FastMotion(), {}, {}};
        Feature.Apply(Config, false);
        if (Feature.Workspace())
            UseTestClipboard(Config, Files.Path, false);
        std::unique_ptr<SessionWindow> Surface;
        std::vector<Input> SessionUiInput;
        perf::DispatchTimes MotionDispatched;
        std::uint64_t Generation = 0;
        DesktopService Viewer(Files.Path / "viewer", "Test viewer", std::move(Config));
        try
        {
            WaitFor([&] { return std::filesystem::exists(Files.Path / "pairing"); },
                "host did not provide an addition code", Viewer);
            auto Code = PairCode::Parse(Read(Files.Path / "pairing"));
            std::filesystem::remove(Files.Path / "pairing");
            if (!Code)
                throw std::runtime_error("host produced an invalid addition code");
            if (Feature.Hub() && (Code->HubCertificate != Feature.Pin || !Code->Str().starts_with("LR2:")))
                throw std::runtime_error("missing LR2 trust binding");
            if (Feature.Mode == L"hub-pin")
                (*Code->HubCertificate)[0] ^= 0xff;
            Viewer.Pair(*Code);
            if (Feature.Mode == L"hub-pin" || Feature.Mode == L"hub-unknown")
            {
                WaitFor(
                    [&]
                    {
                        const auto State = Viewer.Snapshot();
                        return State.Peers.empty() && !State.Status.empty() &&
                            State.Status.find("waiting for local confirmation") == State.Status.npos;
                    },
                    "hub admission or incorrect certificate was not rejected", Viewer, 20s);
                if (Host.Stop())
                    throw std::runtime_error("host did not exit after rejected pairing");
                std::cout << "Hub refused pairing before a trust record was created: "
                          << Viewer.Snapshot().Status << '\n';
                return;
            }
            WaitFor([&] { return Viewer.Snapshot().Peers.size() == 1; }, "two-process pairing failed",
                Viewer);
            const auto Peer = Viewer.Snapshot().Peers.front();
            if (CaptureDesktop || Feature.Performance() || Feature.ProtectedReceiver() || Feature.Soak())
            {
                WaitFor([&] { return std::filesystem::exists(Files.Path / "direct"); },
                    "host direct connection permission was not saved", Viewer);
            }
            if (Feature.Mode == L"session-ui")
                VerifyInitialWindowSizing();
            if ((CaptureDesktop && !CheckNativeDisplay) || PresentAv1 || Feature.Mode == L"session-ui" ||
                Feature.Performance() || Feature.Soak() || Feature.LiveVideo() ||
                (Feature.QualityMatrix() && !Feature.OffscreenRates()))
            {
                SessionCallbacks Callbacks;
                Callbacks.Input = [&](Input Event)
                {
                    if (Feature.Mode == L"session-ui")
                        SessionUiInput.push_back(Event);
                    if (!Feature.Performance() || !Generation)
                        return;
                    if (Event.Kind == InputKind::Move)
                        MotionDispatched[{Event.A, Event.B}] = perf::Ticks();
                    Viewer.SendInputEvent(Event, Generation);
                };
                Callbacks.Closed = [&] { Viewer.Disconnect(); };
                Callbacks.Details = []
                { return std::wstring(L"TLS 1.3\nDTLS-SRTP\nVideo and network diagnostics"); };
                if (Feature.Mode == L"session-ui")
                    Callbacks.QuickQuality = [](std::optional<unsigned>, std::optional<unsigned>) {};
                Surface = std::make_unique<SessionWindow>(std::move(Callbacks));
                Surface->Create(Feature.Performance() || Feature.Soak() ? L"LanRemote · 本机性能测试"
                        : PresentAv1                                    ? L"LanRemote · 8K AV1 verification"
                                                                        : L"LanRemote · WGC verification");
            }
            auto Quality =
                CaptureDesktop || Feature.Performance() || Feature.Soak() ? HighBitrate : Compatible;
            if (Feature.Motion() && Feature.Mode != L"motion" && Feature.Mode != L"motion-switch" &&
                Feature.Mode != L"motion-fast")
            {
                Quality.Software = false;
                Quality.Codec = Feature.Mode == L"motion-av1" ? VideoCodec::Av1
                    : Feature.Mode == L"motion-hevc"          ? VideoCodec::Hevc
                                                              : VideoCodec::H264;
            }
            if (Av1Rate)
            {
                const auto Profile = std::ranges::find(EightK, Av1Rate, &VideoConfig::Fps);
                if (Profile == EightK.end())
                    throw std::runtime_error("unsupported AV1 test rate");
                Quality = *Profile;
            }
            if (Feature.Hdr())
                Quality = {1920, 1080, 60, 24000, 50, false, VideoCodec::Av1, 0, VideoColor::Hdr10};
            if (Feature.VirtualScreen())
                Quality = {1600, 2560, 60, 24000, 50, false, VideoCodec::Av1, 0, VideoColor::Sdr, true};
            if (Feature.Mode == L"virtual-fallback")
            {
                Quality = Balanced;
                Quality.VirtualDisplay = true;
            }
            if (Feature.Mode == L"adaptive")
            {
                Quality = {1920, 1080, 60, 12000, 35, false, VideoCodec::Av1, MaxNetworkKbps};
            }
            if (Feature.LiveVideo())
            {
                Quality = {1920, 1080, 60, 12000, 35, false,
                    Feature.Mode == L"live-h264" ? VideoCodec::H264 : VideoCodec::Av1, MaxNetworkKbps};
                if (Feature.Mode == L"live-av1-qhd")
                    Quality = {2560, 1440, 30, 9600, 100, false, VideoCodec::Av1};
            }
            if (Feature.QualityMatrix())
                Quality = {1920, 1080, 30, 16000, 35, false, VideoCodec::Av1};
            if (Feature.Mode == L"quality-sizes")
            {
                Quality.MaxWidth = 3840;
                Quality.MaxHeight = 2160;
            }
            Viewer.Connect(Peer.Fingerprint, Peer.Address, Quality,
                Surface ? Surface->RenderHandle() : nullptr, Clock::now(),
                Feature.QualityMatrix() ? FixedQuality : QualityPolicy{});
            if (Feature.Mode == L"turn-pin")
            {
                WaitFor(
                    [&]
                    {
                        const auto State = Viewer.Snapshot();
                        return State.Session.Phase == Phase::Disconnected &&
                            State.Status.find("TURN TLS certificate") != std::string::npos;
                    },
                    "incorrect TURN TLS pin was not refused", Viewer, 24s);
                if (std::filesystem::exists(Files.Path / "streaming") || Host.Stop())
                    throw std::runtime_error("incorrect pin started media");
                std::cout << "Incorrect TURN TLS certificate fingerprint rejected\n";
                return;
            }
            if (CheckNativeDisplay || Feature.Mode == L"virtual-missing")
            {
                const auto Missing = CheckNativeDisplay ? "native 7680x4320 display"
                                                        : "virtual display is disabled or unavailable";
                WaitFor(
                    [&]
                    {
                        const auto State = Viewer.Snapshot();
                        return State.Session.Phase == Phase::Disconnected &&
                            State.Status.find(Missing) != std::string::npos;
                    },
                    "an unavailable display source was not rejected", Viewer);
                if (std::filesystem::exists(Files.Path / "streaming") || Host.Stop())
                {
                    throw std::runtime_error(
                        "the host started media or failed to close after rejecting a display request");
                }
                std::cout << "Host refused unsupported source before starting media: " << Missing << '\n';
                return;
            }
            const auto Streaming = [&]
            {
                const auto Session = Viewer.Snapshot().Session;
                if (Surface)
                {
                    SessionTools Tools;
                    Tools.SourceWidth = Session.SourceWidth;
                    Tools.SourceHeight = Session.SourceHeight;
                    Surface->Update(PresentAv1 ? L"8K AV1 test pattern" : L"Windows Graphics Capture",
                        Session.Video.Width, Session.Video.Height, Session.Phase == Phase::Streaming, false,
                        Tools);
                }
                return Session.Phase == Phase::Streaming && Session.Video.Frames >= 20;
            };
            WaitFor(Streaming, "two-process WebRTC video did not start", Viewer,
                Feature.Hub()       ? 55s
                    : Feature.Wan() ? 40s
                                    : 24s);
            if (Feature.ProtectedReceiver())
            {
                if (!std::filesystem::exists(Files.Path / "protected-confirmation"))
                    throw std::runtime_error("the protected receiver bypassed fresh desktop confirmation");
                WaitFor([&] { return Viewer.Snapshot().Session.ManagedReceiverInput.value_or(false); },
                    "the viewer did not report the installed receiver path", Viewer, 8s);
            }
            auto First = Viewer.Snapshot().Session;
            Generation = First.Generation;
            if (Feature.Hub() && !First.SignalingViaHub)
                throw std::runtime_error("session bypassed the self-hosted signal path");
            if (Feature.Mode == L"session-ui")
            {
                VerifySessionWindow(*Surface, SessionUiInput, First.Video.Width, First.Video.Height);
                Streaming();
            }
            std::cout << "first frame " << First.FirstVideoMs.value_or(-1) << " ms, " << First.Video.Width
                      << 'x' << First.Video.Height << ", received " << First.Video.Frames << " frames, "
                      << First.Encoder << " -> " << First.Video.Backend << '\n';
            if (Feature.QualityMatrix())
            {
                VerifyQualityMatrix(Viewer, First, Quality, Feature.QualityRates(), CaptureDesktop,
                    Streaming);
                Viewer.Disconnect();
                WaitFor([&] { return Viewer.Snapshot().Session.Phase == Phase::Disconnected; },
                    "quality probe did not close", Viewer);
                if (Host.Stop())
                    throw std::runtime_error("quality probe host did not exit cleanly");
                return;
            }
            if (Feature.LiveVideo())
            {
                auto Lower = Quality;
                Lower.MaxWidth = 1280;
                Lower.MaxHeight = 720;
                Lower.Fps = 30;
                for (const auto& Target : {Lower, Quality})
                {
                    const auto Before = Viewer.Snapshot().Session;
                    const auto ChangedAt = Clock::now();
                    Viewer.ChangeQuality(Target, Generation, {});
                    WaitFor(
                        [&]
                        {
                            Streaming();
                            const auto Current = Viewer.Snapshot().Session;
                            if (Current.Generation != Generation || Current.Phase != Phase::Streaming)
                            {
                                throw std::runtime_error(
                                    "video format change interrupted the authenticated session: " +
                                    Viewer.Snapshot().Status);
                            }
                            return Current.TargetFps == Target.Fps && Current.Video.Width &&
                                Current.Video.Height && Current.Video.Width <= Target.MaxWidth &&
                                Current.Video.Height <= Target.MaxHeight &&
                                (Current.Video.Width != Before.Video.Width ||
                                    Current.Video.Height != Before.Video.Height) &&
                                Current.Video.Frames > Before.Video.Frames + 2;
                        },
                        "did not receive frames at the new size", Viewer, 8s);
                    auto Current = Viewer.Snapshot().Session;
                    if (Target.MaxWidth == Quality.MaxWidth &&
                        (Current.Video.Width != First.Video.Width ||
                            Current.Video.Height != First.Video.Height))
                    {
                        throw std::runtime_error("video did not return to its original size");
                    }
                    std::cout << "live " << Current.Video.Width << 'x' << Current.Video.Height << " @ "
                              << Current.TargetFps << " fps, generation " << Current.Generation << ", "
                              << std::chrono::duration_cast<std::chrono::milliseconds>(
                                     Clock::now() - ChangedAt)
                                     .count()
                              << " ms\n";
                }
                auto Impossible = EightK.back();
                auto VirtualMode = Lower;
                VirtualMode.VirtualDisplay = true;
                for (const auto& Target : {Impossible, VirtualMode})
                {
                    const auto Before = Viewer.Snapshot().Session;
                    const auto Expected = Target.VirtualDisplay ? "被控端未启用可用的虚拟屏驱动" : "8K";
                    Viewer.ChangeQuality(Target, Generation, {});
                    WaitFor(
                        [&]
                        {
                            const auto Current = Viewer.Snapshot().Session;
                            if (Current.Generation != Generation || Current.Phase != Phase::Streaming)
                                throw std::runtime_error(
                                    "invalid video change interrupted a working session");
                            return Current.QualityFallback.find(Expected) != std::string::npos &&
                                Current.Video.Width == Before.Video.Width &&
                                Current.Video.Height == Before.Video.Height &&
                                Current.ConfiguredVideo.Codec == Before.ConfiguredVideo.Codec &&
                                Current.Video.Frames > Before.Video.Frames;
                        },
                        "invalid video change was not refused on the live session", Viewer, 8s);
                }
                std::cout << "Unsupported 8K and virtual display requests preserved the video, input "
                             "generation and approval.\n";
                if (!Viewer.Snapshot().Session.RelativePointer)
                    throw std::runtime_error("relative pointer capability was not negotiated");
                Viewer.SendInputEvent({InputKind::RelativeMove, 17, static_cast<std::uint16_t>(-13)},
                    Generation);
                WaitFor([&]
                    { return Read(Files.Path / "input.log").find("7 17 65523\n") != std::string::npos; },
                    "relative pointer input did not reach the session host", Viewer);
                std::cout << "Relative pointer motion reached the host over the ordered input channel.\n";
            }
            if (Feature.Performance() || Feature.Soak() || Feature.Motion())
            {
                if (!Feature.Motion() &&
                    (First.Video.Width != 1920 || First.Video.Height != 1080 || First.TargetFps != 60 ||
                    First.Video.Backend.find("DXVA") == std::string::npos ||
                    First.Encoder.find("Media Foundation") == std::string::npos))
                {
                    throw std::runtime_error("performance test requires the 1080p60 hardware path");
                }
                if (Feature.FastMotion())
                {
                    WaitFor([&] { return Viewer.Snapshot().Session.FastInputActive; },
                        "fast input did not become ready on loopback", Viewer, 5s);
                }
                if (!Feature.Soak())
                    perf::Measure(Viewer, Surface ? static_cast<HWND>(Surface->VideoHandle()) : nullptr, Host.Handle(),
                        Files.Path, MotionDispatched);
                else
                    perf::Soak(Viewer, Host.Handle(), 30min);
                Viewer.Disconnect();
                WaitFor([&] { return Viewer.Snapshot().Session.Phase == Phase::Disconnected; },
                    "performance session did not close", Viewer);
                if (Feature.Mode == L"motion-switch")
                {
                    Quality.Software = false;
                    Viewer.Connect(Peer.Fingerprint, Peer.Address, Quality, nullptr, Clock::now());
                    WaitFor([&] { return Viewer.Snapshot().Session.Phase == Phase::Streaming; },
                        "hardware session did not start", Viewer);
                    const auto Next = Viewer.Snapshot().Session;
                    if (!Next.FirstVideoMs || Next.Generation == First.Generation)
                    {
                        throw std::runtime_error("missing fresh session on reconnect");
                    }
                    std::cout << "reconnect," << *Next.FirstVideoMs << ',' << Next.SetupMs.HostReady << ','
                              << Next.Encoder << " -> " << Next.Video.Backend << '\n';
                    Viewer.Disconnect();
                    WaitFor([&] { return Viewer.Snapshot().Session.Phase == Phase::Disconnected; },
                        "hardware session did not close", Viewer);
                }
                if (Host.Stop())
                    throw std::runtime_error("performance host did not exit cleanly");
                return;
            }
            if (Feature.Mode == L"workspace")
            {
                if (First.AudioShared || !First.ClipboardSupported)
                    throw std::runtime_error("unexpected default workspace permissions");
                if (First.Display != 1 || First.Displays.size() != 2 || !First.Displays.front().Primary)
                {
                    throw std::runtime_error("the primary and alternate displays were not negotiated");
                }
                const auto HostText = Utf8(L"\u88ab\u63a7\u7aef \U0001f4bb");
                const auto ViewerText = Utf8(L"\u4e3b\u63a7\u7aef \U0001f680");
                std::ofstream(Files.Path / "clipboard-host-source", std::ios::binary) << HostText;
                std::ofstream(Files.Path / "clipboard-viewer-source", std::ios::binary) << ViewerText;
                VerifyClipboard(Viewer, true, ClipboardResult::Denied);
                VerifyClipboard(Viewer, false, ClipboardResult::Denied);
                if (std::filesystem::exists(Files.Path / "clipboard-host-result") ||
                    std::filesystem::exists(Files.Path / "clipboard-viewer-result"))
                    throw std::runtime_error("clipboard was written without permission");
                std::ofstream(Files.Path / "grant-clipboard").put('1');
                WaitFor([&] { return std::filesystem::exists(Files.Path / "clipboard-granted"); },
                    "clipboard grant was not applied", Viewer);
                const auto Revision = Viewer.Snapshot().Session.ClipboardRevision;
                Viewer.RequestClipboard(false, First.Generation);
                std::ofstream(Files.Path / "clipboard-viewer-source") << "changed after the send command";
                WaitFor([&] { return Viewer.Snapshot().Session.ClipboardRevision > Revision; },
                    "no clipboard write response", Viewer);
                if (Viewer.Snapshot().Session.ClipboardResult != ClipboardResult::Success ||
                    Read(Files.Path / "clipboard-host-result") != ViewerText)
                    throw std::runtime_error("queued Unicode text changed before delivery");
                VerifyClipboard(Viewer, true, ClipboardResult::Success);
                if (Read(Files.Path / "clipboard-viewer-result") != HostText)
                    throw std::runtime_error("remote Unicode text was not copied");
                std::cout << "Audio is off by default. Clipboard denies both directions before opt-in and "
                             "preserves explicitly submitted Unicode text.\n";

                Viewer.ManageDisplay({DisplayAction::Create, 2560, 1440, 60}, First.Generation);
                WaitFor(
                    [&]
                    {
                        const auto Current = Viewer.Snapshot().Session;
                        return Current.Generation == First.Generation && Current.DisplayDevices &&
                            (Current.DisplayDevices->Status == DisplayStatus::Denied ||
                                Current.DisplayDevices->Status == DisplayStatus::DriverMissing) &&
                            !Current.DisplayDevices->OwnedId && !Current.DisplayCommandPending &&
                            Current.Video.Frames > First.Video.Frames;
                    },
                    "unavailable virtual screen affected the active session", Viewer);

                for (const auto DisplayId : {2u, 1u})
                {
                    Viewer.SelectDisplay(DisplayId, First.Generation);
                    WaitFor(
                        [&]
                        {
                            const auto Current = Viewer.Snapshot().Session;
                            return Current.Generation != First.Generation && Current.Display == DisplayId &&
                                Current.VideoChangeMs && Streaming();
                        },
                        "display source switch failed", Viewer);
                    First = Viewer.Snapshot().Session;
                    Generation = First.Generation;
                    const auto Mode = std::ranges::find(First.Displays, DisplayId, &DisplayMode::Id);
                    if (Mode == First.Displays.end() || First.SourceWidth != Mode->Width ||
                        First.SourceHeight != Mode->Height)
                        throw std::runtime_error(
                            "capture source did not match the selected synthetic display");
                    std::cout << "Selected synthetic display " << DisplayId << ", source "
                              << First.SourceWidth << 'x' << First.SourceHeight << ", output "
                              << First.Video.Width << 'x' << First.Video.Height << ", "
                              << *First.VideoChangeMs << " ms\n";
                }
            }
            else if (Feature.Extensions())
            {
                First = VerifyExtensionLifecycle(Viewer, Files.Path);
                Generation = First.Generation;
            }
            else if (Feature.VideoRollback())
            {
                WaitFor(
                    [&]
                    {
                        const auto Progress = Viewer.Snapshot().Session;
                        return Progress.Capture.Width == Quality.MaxWidth &&
                            Progress.Capture.Height == Quality.MaxHeight && Progress.Capture.Frames > 0;
                    },
                    "the viewer did not receive the actual capture dimensions and counter", Viewer);
                auto Proposed = Quality;
                Proposed.JitterMs = RejectedVideoJitter;
                if (Feature.Mode == L"av1-rollback")
                {
                    Proposed.Codec = VideoCodec::Av1;
                    Proposed.Software = false;
                }
                const auto Started = Clock::now();
                Viewer.ChangeQuality(Proposed, Generation, {VideoSizeMode::Fixed, false, false, false});
                WaitFor(
                    [&]
                    {
                        const auto Current = Viewer.Snapshot().Session;
                        return std::filesystem::exists(Files.Path / "video-start-failed") &&
                            Current.Phase == Phase::Streaming && Current.Generation != First.Generation &&
                            Current.VideoTransition.empty() && Current.Video.Frames >= 5 &&
                            Current.QualityFallback.find("已恢复上次可用画面。被控端未能启动") !=
                            std::string::npos;
                    },
                    "the previous picture did not return after the media startup failure", Viewer, 16s);
                const auto Restored = Viewer.Snapshot().Session;
                if (Restored.ConfiguredVideo.JitterMs != First.ConfiguredVideo.JitterMs ||
                    Restored.ConfiguredVideo.Codec != First.ConfiguredVideo.Codec ||
                    Restored.ConfiguredPolicy != First.ConfiguredPolicy || Restored.ControlConnections != 1 ||
                    Restored.Video.Width != First.Video.Width ||
                    Restored.Video.Height != First.Video.Height || !First.Display ||
                    Restored.Display != First.Display)
                {
                    throw std::runtime_error("rollback did not retain the confirmed display, codec, policy "
                                             "and control connection");
                }
                First = Restored;
                Generation = Restored.Generation;
                std::cout
                    << "Restored the prior codec, display, policy and frames with one authenticated control "
                       "connection after "
                    << std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - Started).count()
                    << " ms\n";
            }
            else if (Feature.Mode == L"system-audio")
            {
                WaitFor(
                    [&]
                    {
                        const auto Info = Viewer.Snapshot().Session;
                        return Info.AudioShared && Info.AudioMuted && Info.Video.AudioBuffers >= 20;
                    },
                    "authorized WASAPI audio was not decoded", Viewer);
                const auto Info = Viewer.Snapshot().Session;
                std::cout << "WASAPI loopback -> Opus / WebRTC -> muted WASAPI output: "
                          << Info.Video.AudioBuffers << " decoded buffers\n";
            }
            else if (Feature.Display())
            {
                const auto Mode = std::ranges::find(First.Displays, First.Display, &DisplayMode::Id);
                if (Mode == First.Displays.end() || !Mode->Primary || !First.Encoder.starts_with("WGC"))
                {
                    throw std::runtime_error("the real capture monitor was not enumerated or captured");
                }
                std::cout << "Windows enumerated " << First.Displays.size() << " active displays; WGC source "
                          << Mode->Id << " is " << Mode->Width << 'x' << Mode->Height << " @ "
                          << Mode->Refresh << " Hz.\n";
            }
            else if (Feature.Files())
            {
                VerifyFiles(Viewer, Files.Path, First.Generation);
            }
            if (Av1Rate)
            {
                if (First.Video.Width != 7680 || First.Video.Height != 4320 || First.TargetFps != Av1Rate ||
                    First.Encoder.find("AV1") == std::string::npos ||
                    First.Video.Backend.find("AV1") == std::string::npos ||
                    First.Video.Caps.find("D3D11Memory") == std::string::npos ||
                    First.Video.Caps.find("P010_10LE") == std::string::npos)
                {
                    throw std::runtime_error("the negotiated AV1 session did not retain its 8K profile");
                }
                std::cout << "AV1 negotiated " << First.TargetFps << " fps, " << First.TargetKbps << " kbps; "
                          << "decoder caps: " << First.Video.Caps << '\n';
                auto Sample = First;
                auto SampledAt = Clock::now();
                const auto SampleAfter = [&](Clock::time_point Earliest)
                {
                    WaitFor(
                        [&]
                        {
                            auto Next = Viewer.Snapshot().Session;
                            if (Next.Phase != Phase::Streaming || Next.Generation != First.Generation)
                            {
                                throw std::runtime_error("AV1 stopped during the sampling window");
                            }
                            if (Next.Video.Frames == Sample.Video.Frames)
                                return false;
                            Sample = std::move(Next);
                            SampledAt = Clock::now();
                            return SampledAt >= Earliest;
                        },
                        "no fresh AV1 frame statistics", Viewer, 6s);
                };
                SampleAfter(SampledAt + 2s);
                const auto SampleStarted = SampledAt;
                const auto BaselineFrames = Sample.Video.Frames;
                SampleAfter(SampledAt + 3s);
                const auto Seconds = std::chrono::duration<double>(SampledAt - SampleStarted).count();
                std::cout << "AV1 " << (Surface ? "D3D11 window" : "fakesink") << " input fps over "
                          << Seconds
                          << " s: " << static_cast<double>(Sample.Video.Frames - BaselineFrames) / Seconds
                          << '\n'
                          << "latest encoded fps: " << Sample.SendFps << ", sink fps: " << Sample.ReceiveFps
                          << ", RTP kbps: " << Sample.BitrateKbps << '\n';
            }
            if (CaptureDesktop && Feature.Mode.empty())
            {
                WaitFor(
                    [&]
                    {
                        return Read(Files.Path / "capture.txt").find("sample encoded fps") !=
                            std::string::npos &&
                            Viewer.Snapshot().Session.ReceiveFps > 0;
                    },
                    "media statistics missing", Viewer);
                const auto Sample = Viewer.Snapshot().Session;
                std::cout << Read(Files.Path / "capture.txt") << "decoder output caps: " << First.Video.Caps
                          << '\n'
                          << "receiver D3D device: " << First.Video.Device << '\n'
                          << "sample receive fps: " << Sample.ReceiveFps << '\n'
                          << "configured bitrate: " << First.TargetKbps
                          << " kbps, sampled RTP bitrate: " << Sample.BitrateKbps << " kbps\n";
                if (!First.Encoder.starts_with("WGC / Media Foundation") ||
                    !First.Video.Backend.starts_with("Direct3D11/DXVA") ||
                    First.Video.Caps.find("D3D11Memory") == std::string::npos ||
                    First.TargetKbps != HighBitrate.Kbps)
                {
                    throw std::runtime_error("desktop probe did not use the high-bitrate hardware WGC path");
                }
            }
            if (Feature.Hdr())
            {
                const bool Pq = Feature.Mode == L"hdr10";
                const auto Expected = Pq ? VideoColor::Hdr10 : VideoColor::Sdr;
                if (First.Color != Expected || First.ToneMapped == Pq ||
                    First.Encoder.find("scRGB") == First.Encoder.npos ||
                    First.Video.Caps.find(Pq ? "bt2100-pq" : "bt709") == First.Video.Caps.npos ||
                    First.Video.Caps.find("P010_10LE") == First.Video.Caps.npos)
                {
                    throw std::runtime_error("unexpected HDR capture, conversion or decoder caps");
                }
                std::cout << "scRGB WGC to " << (Pq ? "BT.2020 PQ" : "tone mapped BT.709") << ": "
                          << First.Video.Caps << '\n';
            }
            if (Feature.Mode == L"virtual" &&
                (First.Video.Width != Quality.MaxWidth || First.Video.Height != Quality.MaxHeight))
            {
                throw std::runtime_error("unexpected virtual display mode or decoded dimensions");
            }
            if (Feature.Mode == L"virtual-fallback")
            {
                if (First.Generation < 2 || First.Requested.VirtualDisplay ||
                    First.QualityFallback.find("virtual display") == std::string::npos)
                    throw std::runtime_error("physical-screen fallback was not exercised");
                std::cout
                    << "Virtual display rejected, physical H.264 session restored with a fresh generation\n";
            }
            if (Feature.Mode == L"adaptive" || Feature.Wan())
            {
                const auto Expected = Feature.Mode == L"turn-udp" || Feature.Mode == L"hub-udp"
                    ? MediaRoute::TurnUdp
                    : Feature.Mode == L"turn-tls" || Feature.Mode == L"turn-fallback" ||
                        Feature.Mode == L"hub-tls" || Feature.Mode == L"hub-fallback"
                    ? MediaRoute::TurnTls
                    : Feature.Wan() ? MediaRoute::Internet
                                    : MediaRoute::Lan;
                if (First.Route != Expected || (Feature.Mode == L"turn-fallback" && First.Generation < 2) ||
                    (Feature.Mode == L"hub-fallback" && First.Generation < 3))
                {
                    throw std::runtime_error("unexpected selected network route");
                }
                WaitFor(
                    [&]
                    {
                        const auto Info = Viewer.Snapshot().Session;
                        return Info.AvailableKbps && Info.TargetKbps != First.TargetKbps &&
                            Info.TargetKbps <= Info.EncoderLimitKbps;
                    },
                    "no congestion feedback or runtime target change", Viewer, 14s);
                const auto Info = Viewer.Snapshot().Session;
                std::cout << "route " << static_cast<unsigned>(Info.Route) << ", attempt " << Info.Generation
                          << ", network ceiling " << Info.Requested.NetworkKbps << " kbps, encoder limit "
                          << Info.EncoderLimitKbps << " kbps, starting target " << First.TargetKbps
                          << " kbps, live target " << Info.TargetKbps << " kbps, estimated "
                          << Info.AvailableKbps << " kbps, actual RTP " << Info.BitrateKbps << " kbps\n";
            }
            const auto Trace = Files.Path / "input.log";
            Viewer.SendInputEvent({InputKind::Move, 1234, 2345}, First.Generation);
            Viewer.SendInputEvent({InputKind::Button, 1, 1}, First.Generation);
            Viewer.SendInputEvent({InputKind::Button, 1, 0}, First.Generation);
            Viewer.SendInputEvent({InputKind::Key, 29, 1}, First.Generation);
            WaitFor([&]
                { return Read(Trace).find("1 1234 2345\n2 1 1\n2 1 0\n4 29 1\n") != std::string::npos; },
                "ordered DataChannel events were not observed", Viewer);

            const auto RecoveryStarted = Clock::now();
            const bool RestartHub = Feature.Mode == L"hub-restart";
            if (RestartHub)
                std::ofstream(Feature.HubFixture / "restart-request").put('1');
            else
                std::filesystem::create_directory(Files.Path / "cut-link");
            WaitFor(
                [&]
                {
                    return (RestartHub || std::filesystem::exists(Files.Path / "link-cut")) &&
                        Read(Trace).find("6 0 0\n") != std::string::npos;
                },
                "input release after losing TLS was not observed", Viewer);
            WaitFor([&] { return Viewer.Snapshot().Session.Generation != First.Generation && Streaming(); },
                "session did not recover after losing TLS", Viewer, 25s);
            auto Resumed = Viewer.Snapshot().Session.Generation;
            Viewer.SendInputEvent({InputKind::Move, 123, 123}, First.Generation);
            Viewer.SendInputEvent({InputKind::Move, 4321, 5432}, Resumed);
            WaitFor([&] { return Read(Trace).find("1 4321 5432\n") != std::string::npos; },
                "input after recovery failed", Viewer);
            std::cout << "recovered video and input "
                      << std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - RecoveryStarted)
                             .count()
                      << " ms after the test requested the cut\n";
            if (Feature.Extensions())
            {
                const auto Restored = Viewer.Snapshot().Session;
                if (Restored.Display != 1 ||
                    Restored.QualityFallback.find("已切回默认显示器") == std::string::npos ||
                    (Restored.DisplayDevices && Restored.DisplayDevices->OwnedId) ||
                    Read(Files.Path / "extensions.log").find("released 1080x1920@30\n") == std::string::npos)
                    throw std::runtime_error(
                        "transport loss did not release the portrait extension and restore primary");
                Viewer.ManageDisplay({DisplayAction::Create, 1920, 1080, 60}, Resumed);
                WaitFor(
                    [&]
                    {
                        const auto Current = Viewer.Snapshot().Session;
                        return Current.Generation == Resumed && Current.Phase == Phase::Streaming &&
                            Current.ControlConnections == Restored.ControlConnections &&
                            Current.Video.Frames > Restored.Video.Frames && Current.Display == Restored.Display &&
                            Current.VideoTransition.empty() && Current.DisplayDevices &&
                            Current.DisplayDevices->OwnedId == 3;
                    },
                    "extension failed after restoring the physical display", Viewer);
                std::cout << "Transport loss released the portrait extension and restored primary with "
                             "working control.\n";
            }
            else if (Feature.Mode == L"workspace")
            {
                VerifyClipboard(Viewer, true, ClipboardResult::Denied);
                std::cout << "Clipboard authorization reset on the new session generation.\n";
                Viewer.SelectDisplay(2, Resumed);
                WaitFor(
                    [&]
                    {
                        const auto Info = Viewer.Snapshot().Session;
                        return Info.Generation != Resumed && Info.Display == 2 && Info.Video.Width == 404 &&
                            Info.Video.Height == 720 && Streaming();
                    },
                    "alternate display did not appear after switching", Viewer);
                Viewer.SendInputEvent({InputKind::Move, 123, 123}, Resumed);
                Resumed = Viewer.Snapshot().Session.Generation;
                std::cout << "Display switch changed the generation and switched to a portrait test source "
                             "at 404x720.\n";
            }
            else if (Feature.Mode == L"system-audio")
            {
                WaitFor(
                    [&]
                    {
                        const auto Info = Viewer.Snapshot().Session;
                        return Info.Generation == Resumed && Info.AudioShared && Info.AudioMuted &&
                            Info.Video.AudioBuffers >= 20;
                    },
                    "audio did not recover with the muted playback setting", Viewer);
            }

            const auto RevokedAt = Clock::now();
            std::filesystem::create_directory(Files.Path / "revoke");
            WaitFor(
                [&]
                {
                    return std::filesystem::exists(Files.Path / "revoked") &&
                        Viewer.Snapshot().Session.Phase == Phase::Disconnected;
                },
                "revocation did not end both sessions", Viewer, 10s);
            const auto Reason = Viewer.Snapshot().Status;
            if (Reason != "the other device revoked trust")
                throw std::runtime_error(
                    "the viewer did not receive the terminal revocation result: " + Reason);
            std::cout
                << "Both sessions stopped after revocation in "
                << std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - RevokedAt).count()
                << " ms\n";
            if (Feature.Extensions())
            {
                WaitFor(
                    [&]
                    {
                        return Read(Files.Path / "extensions.log") ==
                            "created 3840x2160@60\nremoved 3840x2160@60\n"
                            "created 1080x1920@30\nremoved 1080x1920@30\ncreated 1080x1920@30\nreleased "
                            "1080x1920@30\n"
                            "created 1920x1080@60\nreleased 1920x1080@60\n";
                    },
                    "revocation did not release exactly the last owned extension", Viewer);
                std::cout << "Revocation released the sole remaining owned extension.\n";
            }
            Viewer.SendInputEvent({InputKind::Move, 111, 111}, Resumed);
            std::this_thread::sleep_for(200ms);
            auto Events = Read(Trace);
            if (Events.find("1 111 111\n") != std::string::npos ||
                Events.find("1 123 123\n") != std::string::npos)
            {
                throw std::runtime_error("stale input after reconnection or revocation");
            }
            if (Host.Stop())
                throw std::runtime_error("host process did not exit cleanly");
            std::cout << "Pairing, " << (Quality.Codec == VideoCodec::Av1 ? "AV1" : "H.264")
                      << " video, ordered input, transport interruption, release, recovery and live "
                         "revocation passed\n";
        }
        catch (...)
        {
            Host.Stop();
            const auto Failure = Read(Files.Path / "host-failure");
            if (!Failure.empty())
                std::cerr << "host: " << Failure << '\n';
            std::cerr << Read(Files.Path / "host-status");
            throw;
        }
    }

    // 两端分别使用内存剪贴板，测试不会读取或覆盖交互用户的系统剪贴板。
    void RunTextShortcuts()
    {
        media::Initialize({});
        Fixture Root;
        const auto Ports = AvailablePorts();
        struct TextBuffer
        {
            std::mutex Mutex;
            Bytes Text;

            void Copy(std::string_view Value)
            {
                std::scoped_lock Guard(Mutex);
                Text = ToBytes(Value);
            }

            bool Contains(std::string_view Value)
            {
                std::scoped_lock Guard(Mutex);
                return Text == ToBytes(Value);
            }

            void Attach(DesktopOptions& Options)
            {
                Options.TestReadClipboard = [this]
                {
                    std::scoped_lock Guard(Mutex);
                    return ClipboardContent{Text.empty() ? ClipboardResult::Empty : ClipboardResult::Success,
                        Text};
                };
                Options.TestWriteClipboard = [this](std::span<const std::uint8_t> Content)
                {
                    std::scoped_lock Guard(Mutex);
                    Text.assign(Content.begin(), Content.end());
                    return ClipboardResult::Success;
                };
            }
        } Local, Remote;
        DesktopOptions HostOptions;
        HostOptions.Control = Ports.Control;
        HostOptions.Pair = Ports.Pairing;
        HostOptions.TestInterface = Loopback;
        HostOptions.TestPattern = true;
        HostOptions.DefaultClipboardShare = true;
        DesktopOptions ViewerOptions = HostOptions;
        ViewerOptions.TestPattern = false;
        Local.Attach(ViewerOptions);
        Remote.Attach(HostOptions);
        std::atomic<int> Completed{0}, Rejected{0};
        DesktopService Host(Root.Path / "host", "TestHost", HostOptions);
        DesktopService Viewer(Root.Path / "viewer", "TestViewer", ViewerOptions);
        Host.Listen(Loopback);
        Host.LoginAccount("local-test", "test-only-497");
        Viewer.LoginAccount("local-test", "test-only-497");
        WaitFor([&]
            {
                const auto H = Host.Snapshot();
                return H.LanListening && H.Account.LanTag && Viewer.Snapshot().Account.LanTag == H.Account.LanTag;
            }, "loopback fixture not ready", Host);
        Viewer.ConnectLanAccount(Host.Fingerprint(), {Loopback.Address, Ports.Control}, "TestHost",
            Compatible, nullptr);
        WaitFor([&] { return Viewer.Snapshot().Session.ClipboardSync && Host.Snapshot().Session.ClipboardAllowed; },
            "no shared clipboard", Viewer);
        const auto Generation = Viewer.Snapshot().Session.Generation;
        const auto Paste = [&](std::string_view Value)
        {
            Local.Copy(Value);
            Completed = 0;
            Viewer.ClipboardShortcut(Generation, [&, Value](bool Ready)
                { Completed = Ready && Remote.Contains(Value) ? 1 : -1; });
            WaitFor([&] { return Completed.load() != 0; }, "paste timed out", Viewer);
            if (Completed != 1)
                throw std::runtime_error("paste preceded clipboard delivery");
        };
        Paste("本机到远端\r\nHello");
        Viewer.ClipboardShortcut(Generation, {});
        std::this_thread::sleep_for(55ms);
        Remote.Copy("远端到本机 · café");
        WaitFor([&] { return Local.Contains("远端到本机 · café"); }, "copy did not reach viewer", Viewer);
        Paste("本机到远端\r\nHello");
        Viewer.SyncClipboard(false, Generation);
        WaitFor([&] { return !Viewer.Snapshot().Session.ClipboardSync; }, "disable failed", Viewer);
        Local.Copy("local only");
        Viewer.ClipboardShortcut(Generation, [&](bool Ready) { Rejected = Ready ? -1 : 1; });
        WaitFor([&] { return Rejected.load() != 0; }, "disabled paste did not complete", Viewer);
        if (Rejected != 1 || Remote.Contains("local only"))
            throw std::runtime_error("disabled clipboard shared content");
        Viewer.Disconnect();
        WaitFor([&] { return Viewer.Snapshot().Session.Phase == Phase::Disconnected; },
            "disconnect timed out", Viewer);
        std::cout << "Two-way clipboard, paste ordering, repeated copy and disabled sync passed\n";
    }

    void RunOfflineAccountAndClipboard()
    {
        media::Initialize({});
        Fixture Root;
        const auto Ports = AvailablePorts();

        // 1) 验证富剪贴板元数据校验、图片 PNG 编解码与 CF_HDROP 文件写入/读取。
        const auto Staging = PrepareClipboardStagingDirectory(Root.Path / L"stage", false);
        const auto SampleFile = Root.Path / L"sample-doc.txt";
        {
            std::ofstream Out(SampleFile, std::ios::binary);
            Out << "LanRemote shared clipboard file payload 12345";
        }
        const auto HiddenOwner = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE,
            nullptr, nullptr, nullptr);
        const std::unique_ptr<HWND__, decltype(&DestroyWindow)> OwnerGuard(HiddenOwner, DestroyWindow);
        if (WriteFilesClipboard(HiddenOwner, {SampleFile}) != ClipboardResult::Success)
        {
            throw std::runtime_error("WriteFilesClipboard failed");
        }
        const auto ReadBackFiles = ClipboardFiles(HiddenOwner);
        if (ReadBackFiles.size() != 1 || ReadBackFiles.front() != SampleFile)
        {
            throw std::runtime_error("ClipboardFiles round-trip mismatch");
        }
        // 最小合法 1x1 红色 PNG 图片往返测试。
        static constexpr std::uint8_t TinyPng[]{
            0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
            0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53,
            0xDE, 0x00, 0x00, 0x00, 0x0C, 0x49, 0x44, 0x41, 0x54, 0x08, 0xD7, 0x63, 0xF8, 0xCF, 0xC0, 0x00,
            0x00, 0x03, 0x01, 0x01, 0x00, 0x18, 0xDD, 0x8D, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E,
            0x44, 0xAE, 0x42, 0x60, 0x82};
        if (WriteImageClipboardPng(HiddenOwner, TinyPng) != ClipboardResult::Success)
        {
            throw std::runtime_error("WriteImageClipboardPng failed");
        }
        const auto ReadBackPng = ReadImageClipboardPng(HiddenOwner);
        if (ReadBackPng.size() < 24 || ReadBackPng[0] != 0x89 || ReadBackPng[1] != 0x50)
        {
            throw std::runtime_error("ReadImageClipboardPng round-trip failed");
        }

        // 2) 验证零中继离线同账号局域网直连 + 同账号自动免批准 + 默认开启剪贴板共享。
        DesktopOptions HostOptions;
        HostOptions.Control = Ports.Control;
        HostOptions.Pair = Ports.Pairing;
        HostOptions.TestInterface = Loopback;
        HostOptions.TestPattern = true;
        HostOptions.ClipboardOwner = HiddenOwner;
        HostOptions.DefaultClipboardShare = true;
        HostOptions.ClipboardStagingRoot = Staging / L"host";
        DesktopOptions ViewerOptions;
        ViewerOptions.Control = Ports.Control;
        ViewerOptions.Pair = Ports.Pairing;
        ViewerOptions.TestInterface = Loopback;
        ViewerOptions.ClipboardOwner = HiddenOwner;
        ViewerOptions.DefaultClipboardShare = true;
        ViewerOptions.ClipboardStagingRoot = Staging / L"viewer";

        // 在发布回调里检查第一个 Streaming 快照，避免后续遥测刷新掩盖中间状态。
        std::atomic<DesktopService*> Observer{nullptr};
        std::atomic<int> FirstSync{-1};
        ViewerOptions.StateChanged = [&]
        {
            const auto* Service = Observer.load();
            if (!Service || FirstSync.load() >= 0)
                return;
            const auto Info = Service->Snapshot().Session;
            if (Info.Phase == Phase::Streaming)
                FirstSync.store(Info.ClipboardSync ? 1 : 0);
        };
        DesktopService Host(Root.Path / "host", "OfflineHost", HostOptions);
        DesktopService Viewer(Root.Path / "viewer", "OfflineViewer", ViewerOptions);
        Observer.store(&Viewer);
        Host.Listen(Loopback);
        Host.LoginAccount("lan-user", "secret-pass-99");
        Viewer.LoginAccount("lan-user", "secret-pass-99");
        WaitFor([&]
            {
                const auto H = Host.Snapshot();
                const auto V = Viewer.Snapshot();
                return H.LanListening && H.Account.LanTag.has_value() && V.Account.LanTag == H.Account.LanTag;
            },
            "offline LAN account tags did not match", Host);
        Viewer.ConnectLanAccount(Host.Fingerprint(), {Loopback.Address, Ports.Control}, "OfflineHost",
            Compatible, nullptr);
        WaitFor([&]
            {
                const auto H = Host.Snapshot();
                const auto V = Viewer.Snapshot();
                if (H.Confirmation.has_value())
                {
                    throw std::runtime_error("same-account LAN connection unexpectedly asked for approval");
                }
                return H.Session.Phase == Phase::Streaming && V.Session.Phase == Phase::Streaming &&
                    FirstSync.load() >= 0;
            },
            "same-account LAN direct connection did not stream without approval", Viewer);
        const auto HostSession = Host.Snapshot().Session;
        const auto ViewerSession = Viewer.Snapshot().Session;
        if (FirstSync.load() != 1)
        {
            throw std::runtime_error("first streaming snapshot omitted the negotiated clipboard state");
        }
        if (!HostSession.ClipboardAllowed || !ViewerSession.ClipboardSync)
        {
            throw std::runtime_error("clipboard was not shared by default on same-account LAN session");
        }
        Viewer.Disconnect();
        WaitFor([&]
            {
                return Host.Snapshot().Session.Phase == Phase::Disconnected &&
                    Viewer.Snapshot().Session.Phase == Phase::Disconnected;
            },
            "offline LAN account session did not disconnect", Viewer);
        Observer.store(nullptr);
        std::cout << "Offline same-account LAN auto-approve and default rich clipboard passed\n";
    }

} // namespace

int main()
try
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    int Count = 0;
    auto* RawArgs = CommandLineToArgvW(GetCommandLineW(), &Count);
    const std::unique_ptr<wchar_t*, decltype(&LocalFree)> Args(RawArgs, LocalFree);
    if (Count == 2 && std::wstring_view(RawArgs[1]) == L"--text-shortcuts")
    {
        RunTextShortcuts();
        return 0;
    }
    if (Count == 2 && std::wstring_view(RawArgs[1]) == L"--offline-account-clipboard")
    {
        RunOfflineAccountAndClipboard();
        return 0;
    }
    if (Count == 2 && std::wstring_view(RawArgs[1]) == L"--sas-policy")
    {
        RunSasPolicy();
        return 0;
    }
    if (Count == 1 || (Count == 2 && std::wstring_view(RawArgs[1]) == L"--unattended-access"))
    {
        RunUnattendedAccess();
        if (Count == 2)
            return 0;
    }
    if (Count == 3 && std::wstring_view(RawArgs[1]) == L"--seed-hub")
    {
        const std::filesystem::path Path(RawArgs[2]);
        if (!std::filesystem::create_directory(Path))
            throw std::runtime_error("hub fixture must be a new directory");
        std::ofstream Admissions(Path / "devices.allow");
        for (const auto* Role : {"host", "viewer"})
            Admissions << Hex(IdentityStore(Path / Role).LoadOrCreate(Role).Fingerprint) << '\n';
        return Admissions ? 0 : 1;
    }
    if (Count == 3 && std::wstring_view(RawArgs[1]) == L"--seed-workspace")
    {
        const std::filesystem::path Dir(RawArgs[2]);
        if (!std::filesystem::create_directory(Dir))
            throw std::runtime_error("a new isolated profile is required");
        std::vector<Peer> Peers;
        DevicePreferences Preferences;
        constexpr std::array Names{"书房工作站", "影音主机", "开发笔记本"};
        for (unsigned I = 0; I < Names.size(); ++I)
        {
            Digest Id{};
            Id.back() = static_cast<std::uint8_t>(I + 1);
            Peers.push_back({Id, Names[I], {{0xc000020bu + I}, ControlPort}, false});
        }
        Preferences[Peers.front().Fingerprint].LastConnected =
            std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count() -
            300;
        TrustStore(Dir / "trust.bin").Save(Peers);
        SaveDevicePreferences(Dir / "device-preferences.bin", Preferences);
        return 0;
    }
    const auto Feature = ReadFeature(Count, RawArgs);
    if (Feature.Mode == L"hub-pair-code" || Feature.Mode == L"hub-pair-legacy")
    {
        RunHubPairing(Feature);
        return 0;
    }
    const bool CheckNativeDisplay = Count == 2 && std::wstring_view(RawArgs[1]) == L"--check-8k-source";
    const bool CaptureDesktop = CheckNativeDisplay || Feature.Hdr() || Feature.Display() ||
        Feature.Mode == L"virtual" || (Count > 1 && std::wstring_view(RawArgs[Count - 1]) == L"--desktop");
    if (CaptureDesktop)
        media::Initialize({});
    if (Count >= 5 && std::wstring_view(RawArgs[1]) == L"host")
    {
        const std::filesystem::path Path = RawArgs[2];
        const TestPorts Ports{static_cast<std::uint16_t>(std::stoul(RawArgs[3])),
            static_cast<std::uint16_t>(std::stoul(RawArgs[4]))};
        try
        {
            RunHost(Path, Ports, CaptureDesktop, Feature);
        }
        catch (const std::exception& Error)
        {
            std::ofstream(Path / "host-failure") << Error.what();
            return 1;
        }
    }
    else
    {
        const bool Av1Probe = (Count == 3 || Count == 4) && std::wstring_view(RawArgs[1]) == L"--8k-av1";
        const bool PresentAv1 = Av1Probe && Count == 4 && std::wstring_view(RawArgs[3]) == L"--present";
        const auto Av1Rate = CheckNativeDisplay ? 30u
            : Av1Probe                          ? static_cast<unsigned>(std::stoul(RawArgs[2]))
                                                : 0u;
        RunViewer(CaptureDesktop, Av1Rate, CheckNativeDisplay, PresentAv1, Feature);
    }
    return 0;
}
catch (const std::exception& Error)
{
    std::cerr << Error.what() << '\n';
    return 1;
}
