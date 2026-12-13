/** @file
 * @brief 普通 Linux 用户从本地终端启动、配对、批准和撤销的局域网终端宿主。
 */
#include <LanRemote/Core/Authorization.hpp>
#include <LanRemote/Terminal/Terminal.hpp>
#include <LanRemote/Terminal/TerminalHost.hpp>
#include "Lan.hpp"
#ifdef LR_TERMINAL_KEYRING
#include "Profile.hpp"
#endif

#include <openssl/rand.h>

#include <algorithm>
#include <charconv>
#include <iostream>
#include <optional>
#include <set>
#include <sstream>
#include <unistd.h>

namespace
{
    using namespace std::chrono_literals;
    using lr::asio::awaitable;
    using Wire = std::shared_ptr<lr::ControlChannel>;

    struct Profile
    {
        lr::Identity Identity;
        std::vector<lr::Peer> Peers;
        std::function<void(const std::vector<lr::Peer>&)> Persist;
    };

    auto IdentityFor(bool Ephemeral, const std::string& Name) -> Profile
    {
        if (Ephemeral)
        {
            return {lr::CreateIdentity(Name), {}, [](const auto&) {}};
        }
#ifdef LR_TERMINAL_KEYRING
        auto Saved = lanremote::LoadProfile(Name, nullptr);
        if (Saved.Persistent)
        {
            return {std::move(Saved.Identity), std::move(Saved.Peers), std::move(Saved.Persist)};
        }
#endif
        throw std::runtime_error("secure keyring unavailable; unlock it or explicitly choose --ephemeral");
    }

    class Receiver
    {
    public:
        Receiver(lr::IPv4 Address, std::string Name, Profile Saved)
            : Address_(Address), Name_(std::move(Name)), Profile_(std::move(Saved)),
              Trust_(Profile_.Peers), Tls_(Profile_.Identity, true),
              Terminals_([this] { PrintSessions(); }, [this] { return !Closing_; }) {}

        auto Run(std::uint16_t Control, std::uint16_t Pair) -> void
        {
            const lr::asio::ip::address_v4 Ip(Address_.Value);
            Control_.emplace(Io_, lr::Tcp::endpoint(Ip, Control), false);
            Pair_.emplace(Io_, lr::Tcp::endpoint(Ip, Pair), false);
            lr::asio::co_spawn(Io_, Accept(*Control_, false), lr::asio::detached);
            lr::asio::co_spawn(Io_, Accept(*Pair_, true), lr::asio::detached);
            lr::asio::co_spawn(Io_, Commands(), lr::asio::detached);
            Signals_.async_wait([this](const auto& Error, int) { if (!Error) Stop(); });
            std::cout << "READY " << Control_->local_endpoint().port() << "\n"
                << "pair | allow ID | deny ID | status | end ID | revoke FINGERPRINT | quit" << std::endl;
            Io_.run();
        }

    private:
        struct Approval
        {
            std::uint64_t Id;
            lr::Digest Owner;
            std::optional<bool> Decision;
        };

        auto PrintSessions() -> void
        {
            for (const auto& Item : Terminals_.Inventory())
            {
                std::cout << "SESSION " << Item.Id << " " << Item.Pid << " " << Item.Peer
                    << (Item.Attached ? " attached" : " detached") << std::endl;
            }
        }

        auto Stop() -> void
        {
            if (Closing_) return;
            Closing_ = true;
            Window_.Close();
            if (Control_) Control_->close();
            if (Pair_) Pair_->close();
            ApprovalTimer_.cancel();
            Input_.close();
            Signals_.cancel();
            for (const auto& Channel : Connections_) Channel->Close();
            Terminals_.Clear();
        }

        auto NewCode() -> void
        {
            lr::Digest Random{};
            if (RAND_bytes(Random.data(), static_cast<int>(Random.size())) != 1)
            {
                throw std::runtime_error("could not generate pairing token");
            }
            const auto Until = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()) + 90s;
            const auto Token = lr::DatedPairToken(Random, Until);
            Window_.Open(Token, lr::Clock::now() + 90s);
            const lr::PairCode Code{{Address_, Pair_->local_endpoint().port()}, Profile_.Identity.Fingerprint, Token};
            std::cout << "PAIR " << Code.Str() << std::endl;
        }

        auto Command(std::string Line) -> void
        {
            std::istringstream In(Line);
            std::string Action;
            In >> Action;
            if (Action == "quit") Stop();
            else if (Action == "pair") NewCode();
            else if (Action == "status")
            {
                PrintSessions();
                for (const auto& Peer : Trust_.Peers())
                {
                    std::cout << "PEER " << lr::Hex(Peer.Fingerprint) << " " << Peer.Name << std::endl;
                }
            }
            else if (Action == "revoke")
            {
                std::string Id;
                In >> Id;
                if (const auto Fingerprint = lr::Unhex(Id))
                {
                    auto Next = Trust_;
                    if (!Next.Revoke(*Fingerprint)) return;
                    Terminals_.Revoke(*Fingerprint);
                    if (Pending_ && Pending_->Owner == *Fingerprint)
                    {
                        Pending_->Decision = false;
                        ApprovalTimer_.cancel();
                    }
                    Profile_.Persist(Next.Peers());
                    Trust_ = std::move(Next);
                }
            }
            else
            {
                std::uint64_t Id;
                if (!(In >> Id)) return;
                if (Action == "end") Terminals_.End(Id);
                else if ((Action == "allow" || Action == "deny") && Pending_ && Pending_->Id == Id &&
                    !Pending_->Decision.has_value())
                {
                    Pending_->Decision = Action == "allow";
                    ApprovalTimer_.cancel();
                }
            }
        }

        auto Commands() -> awaitable<void>
        {
            std::string Buffer;
            try
            {
                while (!Closing_)
                {
                    const auto Size = co_await lr::asio::async_read_until(Input_, lr::asio::dynamic_buffer(Buffer, 2048),
                        '\n', lr::asio::use_awaitable);
                    auto Line = Buffer.substr(0, Size - 1);
                    Buffer.erase(0, Size);
                    Command(std::move(Line));
                }
            }
            catch (const std::exception&) { Stop(); }
        }

        auto Accept(lr::Tcp::acceptor& Socket, bool Pairing) -> awaitable<void>
        {
            while (!Closing_)
            {
                auto Channel = std::make_shared<lr::ControlChannel>(Io_.get_executor(), Tls_, true);
                boost::system::error_code Error;
                co_await Socket.async_accept(Channel->Socket(), lr::asio::redirect_error(lr::asio::use_awaitable, Error));
                if (Error) co_return;
                const lr::IPv4 Peer{Channel->Socket().remote_endpoint().address().to_v4().to_uint()};
                const bool Local = (Address_.Value == 0x7f000001 && Peer == Address_) ||
                    lanremote::LocalAddress(Peer) == Address_;
                if (!Local || Connections_.size() >= 6) continue;
                Connections_.insert(Channel);
                lr::asio::co_spawn(Io_, Handle(Channel, Peer, Pairing), lr::asio::detached);
            }
        }

        auto Approve(Wire Channel, const lr::Digest& Owner, std::string_view Kind,
            std::string_view Name, lr::Bytes Label = {}) -> awaitable<bool>
        {
            if (Pending_) co_return false;
            Pending_.emplace(Approval{++Sequence_, Owner, {}});
            try
            {
                co_await Channel->Write(lr::Kind::Pending, std::move(Label), 5s);
                std::cout << "REQUEST " << Sequence_ << " " << Kind << " " << Name << " " << lr::Hex(Owner) << std::endl;
                if (!Pending_->Decision && !Closing_)
                {
                    ApprovalTimer_.expires_after(35s);
                    boost::system::error_code Error;
                    co_await ApprovalTimer_.async_wait(lr::asio::redirect_error(lr::asio::use_awaitable, Error));
                }
            }
            catch (const std::exception&) { Pending_.reset(); throw; }
            const bool Allowed = !Closing_ && Pending_->Decision.value_or(false) && Channel->Open();
            Pending_.reset();
            co_return Allowed;
        }

        auto Handle(Wire Channel, lr::IPv4 Address, bool Pairing) -> awaitable<void>
        {
            try
            {
                const auto Id = co_await Channel->Handshake([&](const lr::Digest& Value) {
                    return Value != Profile_.Identity.Fingerprint && (Pairing ? Window_.Active(lr::Clock::now()) :
                        Trust_.Find(Value) != nullptr); }, 8s);
                auto First = co_await Channel->Read(8s);
                bool Handled = false;
                if (Pairing && (First.Kind == lr::Kind::Pair || First.Kind == lr::Kind::PairNamed))
                {
                    const auto [Name, Token] = lr::ReadPairRequest(First.Body);
                    if (Window_.Consume(Token, lr::Clock::now()) &&
                        co_await Approve(Channel, Id, "pair", Name, First.Kind == lr::Kind::PairNamed ?
                            lr::ToBytes(Name_) : lr::Bytes{}))
                    {
                        auto Next = Trust_;
                        Next.Revoke(Id);
                        Next.Add({Id, Name, {Address, lr::ControlPort}, false});
                        Profile_.Persist(Next.Peers());
                        Trust_ = std::move(Next);
                        co_await Channel->Write(lr::Kind::Paired, lr::MakePaired(Name_, Control_->local_endpoint().port()), 5s);
                        Handled = true;
                    }
                }
                else if (!Pairing && Trust_.Find(Id))
                {
                    if (First.Kind == lr::Kind::ToolCapabilities && First.Body.empty())
                    {
                        // Bit 3 identifies a POSIX host. Bit 1 grants the ability to request a terminal.
                        co_await Channel->Write(lr::Kind::ToolCapabilitiesReply, lr::Bytes(1, 10), 5s);
                        Handled = true;
                    }
                    else if (First.Kind == lr::Kind::OpenTerminal || First.Kind == lr::Kind::OpenProjectTerminal)
                    {
                        const auto Owner = *Trust_.Find(Id);
                        auto Request = lr::terminal::ReadOpenRequest(First);
                        const auto Label = Owner.Name + " " + Request.DirectoryLabel;
                        if (co_await Approve(Channel, Id, "terminal", Label) && Trust_.Find(Id))
                        {
                            co_await Terminals_.Run(Channel, Owner, std::move(Request));
                            Handled = true;
                        }
                    }
                }
                if (!Handled) co_await Channel->Write(lr::Kind::Reject,
                    lr::Bytes(1, static_cast<std::uint8_t>(lr::Rejection::Declined)), 5s);
            }
            catch (const std::exception&) {}
            Channel->Close();
            Connections_.erase(Channel);
        }

        lr::IPv4 Address_;
        std::string Name_;
        Profile Profile_;
        lr::TrustRegistry Trust_;
        lr::TlsContext Tls_;
        lr::asio::io_context Io_;
        lr::terminal::TerminalHost Terminals_;
        lr::asio::posix::stream_descriptor Input_{Io_, dup(STDIN_FILENO)};
        lr::asio::signal_set Signals_{Io_, SIGINT, SIGTERM};
        lr::asio::steady_timer ApprovalTimer_{Io_};
        std::optional<lr::Tcp::acceptor> Control_, Pair_;
        std::set<Wire> Connections_;
        lr::PairingWindow Window_;
        std::optional<Approval> Pending_;
        std::uint64_t Sequence_ = 0;
        bool Closing_ = false;
    };

    auto Port(std::string_view Value) -> std::uint16_t
    {
        std::uint16_t Parsed = 0;
        const auto [End, Error] = std::from_chars(Value.data(), Value.data() + Value.size(), Parsed);
        if (Error != std::errc{} || End != Value.data() + Value.size()) throw std::invalid_argument("invalid port");
        return Parsed;
    }
}

int main(int Count, char** Arguments)
try
{
    if (Count < 2 || !lr::terminal::Terminal::Available())
    {
        std::cerr << "Run as a login user: lanremote-terminal-host LAN_IPV4 [--ephemeral] [--ports CONTROL PAIR]\n";
        return 2;
    }
    const auto Ip = lr::IPv4::Parse(Arguments[1]);
    if (!Ip || (!Ip->IsLocalRange() && Ip->Value != 0x7f000001)) throw std::invalid_argument("LAN IPv4 required");
    std::uint16_t Control = lr::ControlPort, Pair = lr::PairingPort;
    bool Ephemeral = false;
    for (int I = 2; I < Count; ++I)
    {
        const std::string_view Option(Arguments[I]);
        if (Option == "--ephemeral") Ephemeral = true;
        else if (Option == "--ports" && Count - I > 2)
        {
            Control = Port(Arguments[++I]);
            Pair = Port(Arguments[++I]);
        }
        else throw std::invalid_argument("unknown option");
    }
    std::array<char, 256> Host{};
    if (gethostname(Host.data(), Host.size() - 1) != 0) throw std::runtime_error("hostname unavailable");
    const auto Name = lr::CleanName(Host.data());
    Receiver Service(*Ip, Name, IdentityFor(Ephemeral, Name));
    Service.Run(Control, Pair);
    return 0;
}
catch (const std::exception& Error)
{
    std::cerr << Error.what() << '\n';
    return 1;
}
