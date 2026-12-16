#include <LanRemote/Signaling/Control.hpp>

#include <openssl/pem.h>
#include <openssl/rand.h>

#include <ctime>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <sstream>
#ifdef LR_TEST_WINDOWS_CREDENTIALS
#include <LanRemote/Platform/Windows/Credentials.hpp>
#include <windows.h>
#include <barrier>
#include <random>
#endif

using namespace lr;
using namespace std::chrono_literals;
constexpr IPv4 Loopback{0x7f000001};

#ifdef LR_TEST_WINDOWS_CREDENTIALS
struct Fixture
{
    std::filesystem::path Path;

    Fixture()
    {
        Path = std::filesystem::temp_directory_path() /
            ("LanRemote-tls-" + std::to_string(std::random_device{}()));
        if (!std::filesystem::create_directory(Path))
            throw std::runtime_error("test profile already exists");
    }

    ~Fixture()
    {
        std::error_code Ec;
        std::filesystem::remove_all(Path, Ec);
    }
};
#endif

void Check(bool Condition, const char* Label)
{
    if (!Condition)
        throw std::runtime_error(Label);
}

#ifdef LR_TEST_WINDOWS_CREDENTIALS
void VerifyCredentialFailures(const std::filesystem::path& Root)
{
    const auto Settings = Root / "settings.bin";
    Check(LoadUserSettings(Settings).empty(), "missing settings did not return defaults");
    SaveUserSettings(Settings, {});
    Check(LoadUserSettings(Settings).empty(), "valid encrypted empty settings did not round trip");

    const auto CheckFailure = [](const auto& Load, std::string_view Expected)
    {
        try
        {
            Load();
        }
        catch (const std::runtime_error& Error)
        {
            Check(std::string_view(Error.what()).starts_with(Expected), "unexpected credential error");
            return;
        }
        throw std::runtime_error("invalid credential file was accepted");
    };
    std::ofstream(Settings, std::ios::binary).close();
    CheckFailure([&] { (void)LoadUserSettings(Settings); }, "empty credential file");
    std::ofstream(Settings, std::ios::binary) << "invalid DPAPI";
    CheckFailure([&] { (void)LoadUserSettings(Settings); }, "CryptUnprotectData failed");
    std::filesystem::resize_file(Settings, 1024 * 1024);
    CheckFailure([&] { (void)LoadUserSettings(Settings); }, "credential file is too large");

    const auto Directory = Root / "damaged";
    std::filesystem::create_directory(Directory);
    const auto Path = Directory / "identity.bin";
    std::ofstream(Path, std::ios::binary).close();
    const auto LoadIdentity = [&] { (void)IdentityStore(Directory).LoadOrCreate("Test identity"); };
    CheckFailure(LoadIdentity, "empty credential file");
    Check(std::filesystem::file_size(Path) == 0, "empty identity was replaced");
    std::ofstream(Path, std::ios::binary) << "invalid identity";
    CheckFailure(LoadIdentity, "invalid identity file");
    {
        const auto Handle = CreateFileW(Path.c_str(), GENERIC_READ, 0, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        Check(Handle != INVALID_HANDLE_VALUE, "could not lock the identity file");
        const std::unique_ptr<void, decltype(&CloseHandle)> Locked(Handle, CloseHandle);
        CheckFailure(LoadIdentity, "cannot open credential file");
    }
    std::ifstream Preserved(Path, std::ios::binary);
    Check(std::string(std::istreambuf_iterator<char>(Preserved), {}) == "invalid identity",
        "unreadable or corrupt identity was replaced");
}

void VerifyConcurrentIdentity(const std::filesystem::path& Path)
{
    constexpr std::size_t Workers = 8;
    std::barrier Start(static_cast<std::ptrdiff_t>(Workers));
    std::array<std::future<Digest>, Workers> Results;
    for (auto& Result : Results)
    {
        Result = std::async(std::launch::async, [&]
            {
                Start.arrive_and_wait();
                return IdentityStore(Path).LoadOrCreate("Concurrent identity").Fingerprint;
            });
    }
    const auto Winner = Results.front().get();
    for (std::size_t Index = 1; Index < Results.size(); ++Index)
    {
        Check(Results[Index].get() == Winner, "concurrent creator did not reuse the winning identity");
    }
    Check(IdentityStore(Path).LoadOrCreate("Recovered identity").Fingerprint == Winner,
        "winning identity did not survive reload");
    Check(std::distance(std::filesystem::directory_iterator(Path), std::filesystem::directory_iterator{}) == 1,
        "concurrent creation left temporary credential files");
}
#endif

void Trial(const Identity& Host, const Identity& Client, bool RejectHost, bool RejectClient, bool Stall)
{
    asio::io_context Io;
    TlsContext ServerContext(Host, true), ClientContext(Client, false);
    Tcp::acceptor Listener(Io, {asio::ip::address_v4::loopback(), 0});
    const Address Address{Loopback, Listener.local_endpoint().port()};
    auto Server = std::make_shared<ControlChannel>(Io.get_executor(), ServerContext, true);
    auto Viewer = std::make_shared<ControlChannel>(Io.get_executor(), ClientContext, false);
    auto HostJob = asio::co_spawn(
        Io,
        [&]() -> asio::awaitable<void>
        {
            co_await Listener.async_accept(Server->Socket(), asio::use_awaitable);
            const auto Peer = co_await Server->Handshake([&](const Digest& Id)
                { return !RejectClient && Id == Client.Fingerprint; }, 2s);
            Check(Peer == Client.Fingerprint, "mutual TLS peer pin");
            const auto Request = co_await Server->Read(Stall ? 120ms : 2s);
            Check(Request.Kind == Kind::Ping && String(Request.Body) == "ping", "bounded frame");
            co_await Server->Write(Kind::Pong, ToBytes("pong"), 2s);
            Server->Close();
        },
        asio::use_future);
    auto ViewJob = asio::co_spawn(
        Io,
        [&]() -> asio::awaitable<void>
        {
            co_await Viewer->Connect(Loopback, Address, 2s);
            const auto Peer = co_await Viewer->Handshake([&](const Digest& Id)
                { return !RejectHost && Id == Host.Fingerprint; }, 2s);
            Check(Peer == Host.Fingerprint, "host pin");
            if (!Stall)
            {
                co_await Viewer->Write(Kind::Ping, ToBytes("ping"), 2s);
                const auto Response = co_await Viewer->Read(2s);
                Check(Response.Kind == Kind::Pong && String(Response.Body) == "pong", "round-trip frame");
            }
            Viewer->Close();
        },
        asio::use_future);
    asio::steady_timer Shield(Io);
    Shield.expires_after(4s);
    Shield.async_wait(
        [&](boost::system::error_code Error)
        {
            if (!Error)
            {
                Server->Close();
                Viewer->Close();
            }
        });
    const auto Limit = Clock::now() + 5s;
    while (HostJob.wait_for(0s) != std::future_status::ready ||
        ViewJob.wait_for(0s) != std::future_status::ready)
    {
        if (Clock::now() > Limit)
            throw std::runtime_error("test did not terminate");
        Io.run_one();
    }
    auto Failed = [](std::future<void>& Result)
    {
        try
        {
            Result.get();
            return false;
        }
        catch (const boost::system::system_error&)
        {
            return true;
        }
    };
    if (RejectHost)
        Check(Failed(ViewJob) && Viewer->IdentityRejected(), "wrong host identity accepted");
    else if (RejectClient)
        Check(Failed(HostJob) && Server->IdentityRejected(), "unknown client accepted");
    else if (Stall)
        Check(Failed(HostJob), "missing frame accepted");
    else
    {
        ViewJob.get();
        HostJob.get();
    }
}

Identity LoadFixtureIdentity(const std::filesystem::path& Root, const std::string& Name)
{
    const auto Read = [&](const char* Extension)
    {
        std::ifstream Input(Root / (Name + Extension), std::ios::binary);
        Check(Input.is_open(), "could not open relay test identity");
        return std::string(std::istreambuf_iterator<char>(Input), {});
    };
    return RestoreIdentity(Read(".pem"), Read(".key"));
}

void ShortPairTrial(const std::filesystem::path& Root, std::uint16_t Port)
{
    const auto Hub = LoadFixtureIdentity(Root, "server"), Host = LoadFixtureIdentity(Root, "host");
    const auto Viewer = LoadFixtureIdentity(Root, "caller"), Other = LoadFixtureIdentity(Root, "legacy");
    TlsContext HostClient(Host, false), ViewerClient(Viewer, false);
    TlsContext HostInner(Host, true), WrongHostInner(Other, true), WrongViewerInner(Other, false);
    asio::io_context Io;
    const Address Service{Loopback, Port};
    const auto Link = [&](TlsContext& Context)
    { return std::make_shared<HubLink>(Io.get_executor(), Context); };
    const auto NewToken = []
    {
        Digest Token{};
        Check(RAND_bytes(Token.data(), static_cast<int>(Token.size())) == 1,
            "could not generate test pairing token");
        return Token;
    };
    auto Registration = Link(HostClient);
    auto Register = asio::co_spawn(
        Io,
        [&]() -> asio::awaitable<void>
        {
            auto WrongPin = Link(ViewerClient);
            try
            {
                co_await WrongPin->Open(Loopback, Service, Host.Fingerprint, 3s);
            }
            catch (const ProtocolError&)
            {
            }
            Check(WrongPin->CertificateRejected(), "wrong relay pin accepted");
            co_await Registration->Open(Loopback, Service, Hub.Fingerprint, 3s);
            co_await Registration->Write("LISTEN", 3s);
            CheckHubReply(co_await Registration->Read(3s), "READY");

            const auto Token = NewToken();
            auto Publisher = Link(HostClient);
            co_await Publisher->Open(Loopback, Service, Hub.Fingerprint, 3s);
            const auto Offer = co_await Publisher->PublishPairCode(Token, 30s, 3s);
            auto Canceller = Link(HostClient);
            co_await Canceller->Open(Loopback, Service, Hub.Fingerprint, 3s);
            co_await Canceller->CancelPairCode(Token, 3s);
            auto Dial = Link(ViewerClient);
            co_await Dial->Open(Loopback, Service, Hub.Fingerprint, 3s);
            try
            {
                co_await Dial->RedeemPairCode(Offer.Code, 3s);
            }
            catch (const ProtocolError&)
            {
                co_return;
            }
            throw std::runtime_error("cancelled code redeemed");
        },
        asio::use_future);
    Io.run();
    Register.get();

    enum class Mismatch
    {
        None,
        Host,
        Viewer
    };
    for (const auto Mode : {Mismatch::None, Mismatch::Host, Mismatch::Viewer})
    {
        const auto Token = NewToken();
        auto Receiver = std::make_shared<ControlChannel>(Io.get_executor(),
            Mode == Mismatch::Host ? WrongHostInner : HostInner, true);
        auto Sender = std::make_shared<ControlChannel>(Io.get_executor(),
            Mode == Mismatch::Viewer ? WrongViewerInner : ViewerClient, false);
        Io.restart();
        auto Publish = asio::co_spawn(
            Io,
            [&]() -> asio::awaitable<HubPairCode>
            {
                auto Publisher = Link(HostClient);
                co_await Publisher->Open(Loopback, Service, Hub.Fingerprint, 3s);
                co_return co_await Publisher->PublishPairCode(Token, 30s, 3s);
            },
            asio::use_future);
        Io.run();
        const auto Offer = Publish.get();
        Check(Offer.Ttl == 30s && ValidHubPairCode(Offer.Code), "invalid native short-code offer");

        Io.restart();
        auto HostJob = asio::co_spawn(
            Io,
            [&]() -> asio::awaitable<void>
            {
                std::istringstream Request(co_await Registration->Read(3s));
                std::string Op, Ticket, Peer, Purpose, Extra;
                Check(static_cast<bool>(Request >> Op >> Ticket >> Peer >> Purpose) && !(Request >> Extra) &&
                        Op == "IN" && Purpose == "pair-code",
                    "invalid native short-code invitation");
                const auto Expected = Unhex(Peer);
                Check(Expected == Viewer.Fingerprint,
                    "invitation was not bound to the redeeming certificate");
                auto Join = Link(HostClient);
                Receiver->AttachHub(Join);
                co_await Join->Open(Loopback, Service, Hub.Fingerprint, 3s);
                co_await Join->Write("JOIN " + Ticket, 3s);
                CheckHubReply(co_await Join->Read(3s), "OK");
                co_await Receiver->Handshake([&](const Digest& Id) { return Id == Expected; }, 3s);
                const auto First = co_await Receiver->Read(3s);
                Check(First.Kind == Kind::PairNamed && ReadPairRequest(First.Body).second == Token,
                    "inner pairing token mismatch");
                co_await Receiver->Write(Kind::Pending, {}, 3s);
            },
            asio::use_future);
        auto ViewerJob = asio::co_spawn(
            Io,
            [&]() -> asio::awaitable<void>
            {
                auto Dial = Link(ViewerClient);
                Sender->AttachHub(Dial);
                co_await Dial->Open(Loopback, Service, Hub.Fingerprint, 3s);
                const auto Target = co_await Dial->RedeemPairCode(Offer.Code, 3s);
                Check(Target.Token == Token && Target.Fingerprint == Host.Fingerprint,
                    "native redemption identity or token mismatch");
                co_await Sender->Handshake([&](const Digest& Id) { return Id == Target.Fingerprint; }, 3s);
                co_await Sender->Write(Kind::PairNamed, MakePairRequest("Viewer", Target.Token), 3s);
                Check((co_await Sender->Read(3s)).Kind == Kind::Pending,
                    "missing inner pairing confirmation frame");
            },
            asio::use_future);
        Io.run();
        const auto Rejected = [](std::future<void>& Job)
        {
            try
            {
                Job.get();
                return false;
            }
            catch (const boost::system::system_error&)
            {
                return true;
            }
        };
        if (Mode == Mismatch::Host)
            Check(Rejected(ViewerJob) && Sender->IdentityRejected(), "wrong inner host accepted");
        else if (Mode == Mismatch::Viewer)
            Check(Rejected(HostJob) && Receiver->IdentityRejected(), "wrong inner viewer accepted");
        else
        {
            HostJob.get();
            ViewerJob.get();
        }
        Receiver->Close();
        Sender->Close();
    }
}

int main(int Count, char** Args)
try
{
    if (Count == 4 && std::string_view(Args[1]) == "--hub-pair-code")
    {
        ShortPairTrial(Args[2], static_cast<std::uint16_t>(std::stoul(Args[3])));
        std::cout << "Pinned relay lookup, cancellation and inner TLS peer binding passed\n";
        return 0;
    }
#ifdef LR_TEST_WINDOWS_CREDENTIALS
    Fixture Fixture;
    VerifyCredentialFailures(Fixture.Path);
    VerifyConcurrentIdentity(Fixture.Path / "concurrent");
    const auto Host = IdentityStore(Fixture.Path / "host").LoadOrCreate("Host");
    const auto Client = IdentityStore(Fixture.Path / "viewer").LoadOrCreate("Viewer");
    const auto Restored = IdentityStore(Fixture.Path / "host").LoadOrCreate("Host after restart");
    TrustStore Trust(Fixture.Path / "trust.bin");
    Trust.Save(std::array{Peer{Client.Fingerprint, "Viewer", {Loopback, ControlPort}, true}});
    Check(Trust.Load().front().Fingerprint == Client.Fingerprint, "persistent DPAPI trust");
    Trust.Save({});
    Check(Trust.Load().empty(), "atomic removal");
    std::cout << "Windows DPAPI identity and trust persistence passed\n";
#else
    const auto Host = CreateIdentity("Host");
    const auto Client = CreateIdentity("Viewer");
    const auto Restored = RestoreIdentity(Host.CertificatePem, Host.PrivateKeyPem);
#endif
    Check(Host.Fingerprint == Restored.Fingerprint && Host.Fingerprint != Client.Fingerprint,
        "unique identities and stable fingerprint after loading");
    const std::unique_ptr<BIO, decltype(&BIO_free)> Pem(
        BIO_new_mem_buf(Client.CertificatePem.data(), static_cast<int>(Client.CertificatePem.size())),
        BIO_free);
    Check(static_cast<bool>(Pem), "could not read issued certificate");
    const std::unique_ptr<X509, decltype(&X509_free)> Certificate(
        PEM_read_bio_X509(Pem.get(), nullptr, nullptr, nullptr), X509_free);
    const auto LocalTime = std::time(nullptr);
    for (int Lag = 0; Lag < 60; ++Lag)
    {
        auto PeerTime = LocalTime - Lag;
        Check(Certificate && X509_cmp_time(X509_get0_notBefore(Certificate.get()), &PeerTime) < 0,
            "new device certificate fails within the supported clock tolerance");
    }
    Trial(Host, Client, false, false, false);
    unsigned DelegatedSignatures = 0;
    const auto Delegated = RestoreDelegatedIdentity(Client.CertificatePem,
        [&](std::span<const std::uint8_t> Digest)
        {
            ++DelegatedSignatures;
            return SignIdentityDigest(Client, Digest);
        });
    Check(Delegated.PrivateKeyPem.empty() && Delegated.Fingerprint == Client.Fingerprint,
        "delegated identity changed the fingerprint or contained a private key");
    Trial(Host, Delegated, false, false, false);
    Trial(Delegated, Host, false, false, false);
    Check(DelegatedSignatures == 2, "TLS client and server did not use the delegated signer");
    Trial(Host, Client, true, false, false);
    Trial(Host, Client, false, true, false);
    Trial(Host, Client, false, false, true);
    std::cout << "Mutual TLS, host pin mismatch, unknown client and incomplete frame passed\n";
    return 0;
}
catch (const std::exception& Error)
{
    std::cerr << Error.what() << '\n';
    return 1;
}
