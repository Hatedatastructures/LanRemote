#include <LanRemote/Signaling/ProxyDial.hpp>

#include <boost/asio.hpp>
#include <openssl/evp.h>
#include <algorithm>

namespace lr
{
    namespace
    {

        bool Digit(char C)
        {
            return C >= '0' && C <= '9';
        }

        bool Alpha(char C)
        {
            return (C >= 'A' && C <= 'Z') || (C >= 'a' && C <= 'z');
        }

        bool DnsName(std::string_view Host)
        {
            if (Host.ends_with('.'))
                Host.remove_suffix(1);
            if (Host.empty() || Host.size() > 253 || Host.ends_with('.'))
                return false;
            while (!Host.empty())
            {
                const auto Dot = Host.find('.');
                const auto Label = Host.substr(0, Dot);
                if (Label.empty() || Label.size() > 63 || Label.front() == '-' || Label.back() == '-' ||
                    !std::ranges::all_of(Label, [](char C) { return Alpha(C) || Digit(C) || C == '-'; }))
                    return false;
                if (Dot == Host.npos)
                    break;
                Host.remove_prefix(Dot + 1);
            }
            return true;
        }

        std::optional<asio::ip::address> LiteralAddress(std::string_view Host)
        {
            const bool Bracketed = Host.starts_with('[') && Host.ends_with(']');
            if (Bracketed)
                Host = Host.substr(1, Host.size() - 2);
            boost::system::error_code Error;
            auto Address = asio::ip::make_address(Host, Error);
            if (Error || (Bracketed && !Address.is_v6()))
                return {};
            return Address;
        }

        bool UsableAddress(const asio::ip::address& Address)
        {
            return !Address.is_unspecified() && !Address.is_multicast() &&
                !(Address.is_v4() && Address.to_v4() == asio::ip::address_v4::broadcast());
        }

        bool ValidProxyHost(std::string_view Host)
        {
            if (Host.empty() || Host.size() > 254 ||
                !std::ranges::all_of(Host, [](unsigned char C) { return C > 32 && C < 127; }))
                return false;
            if (auto Address = LiteralAddress(Host))
                return UsableAddress(*Address);
            return DnsName(Host) && std::ranges::any_of(Host, [](char C) { return !Digit(C) && C != '.'; });
        }

        bool ValidSecret(std::string_view Value)
        {
            return Value.size() <= 255 &&
                std::ranges::none_of(Value, [](unsigned char C) { return C < 32 || C == 127; });
        }

        std::string BasicCredentials(const ProxySettings& Proxy)
        {
            const std::string Plain = Proxy.User + ':' + Proxy.Password;
            std::string Encoded(4 * ((Plain.size() + 2) / 3) + 1, '\0');
            const int Length = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(Encoded.data()),
                reinterpret_cast<const unsigned char*>(Plain.data()), static_cast<int>(Plain.size()));
            Encoded.resize(static_cast<std::size_t>(Length));
            return Encoded;
        }

        bool FieldOctet(unsigned char C)
        {
            return C == '\t' || (C >= 32 && C != 127);
        }

        bool TokenChar(char C)
        {
            constexpr std::string_view Punctuation = "!#$%&'*+-.^_|~";
            return Alpha(C) || Digit(C) || C == 0x60 || Punctuation.find(C) != Punctuation.npos;
        }

        unsigned HttpStatus(std::string_view Header)
        {
            const auto LineEnd = Header.find("\r\n");
            const auto Line = Header.substr(0, LineEnd);
            if (LineEnd == Header.npos || Line.size() < 13 ||
                (!Line.starts_with("HTTP/1.1 ") && !Line.starts_with("HTTP/1.0 ")) || Line[9] < '1' ||
                Line[9] > '5' || !Digit(Line[10]) || !Digit(Line[11]) || Line[12] != ' ' ||
                !std::ranges::all_of(Line.substr(13), FieldOctet))
                throw ProxyError(ProxyFailure::Protocol);
            const unsigned Status = (Line[9] - '0') * 100 + (Line[10] - '0') * 10 + Line[11] - '0';
            Header.remove_prefix(LineEnd + 2);
            while (Header != "\r\n")
            {
                const auto End = Header.find("\r\n");
                const auto Field = Header.substr(0, End);
                const auto Colon = Field.find(':');
                if (End == Header.npos || !Colon || Colon == Field.npos ||
                    !std::ranges::all_of(Field.substr(0, Colon), TokenChar) ||
                    !std::ranges::all_of(Field.substr(Colon + 1), FieldOctet))
                    throw ProxyError(ProxyFailure::Protocol);
                Header.remove_prefix(End + 2);
            }
            return Status;
        }

        asio::awaitable<void> HttpConnect(Tcp::socket& Socket, Address Target, const ProxySettings& Proxy)
        {
            const std::string Authority = Target.Ip.Str() + ':' + std::to_string(Target.Port);
            std::string Request = "CONNECT " + Authority + " HTTP/1.1\r\nHost: " + Authority + "\r\n";
            if (!Proxy.User.empty())
                Request += "Proxy-Authorization: Basic " + BasicCredentials(Proxy) + "\r\n";
            Request += "\r\n";
            co_await asio::async_write(Socket, asio::buffer(Request), asio::use_awaitable);

            // A CONNECT 2xx transfers ownership at the empty line. read_until could also
            // consume bytes from the tunnel, which has to be handed off as a plain socket.
            std::array<char, 8192> Header;
            std::size_t Used = 0, Total = 0;
            unsigned Informational = 0;
            while (Total < Header.size())
            {
                auto* Append = Header.data() + Used;
                const auto Count = co_await Socket.async_receive(asio::buffer(Append, Header.size() - Total),
                    Tcp::socket::message_peek, asio::use_awaitable);
                if (!Count)
                    throw ProxyError(ProxyFailure::Transport);
                const auto End =
                    std::string_view(Header.data(), Used + Count).find("\r\n\r\n", Used > 3 ? Used - 3 : 0);
                const auto Consume = End == std::string_view::npos ? Count : End + 4 - Used;
                co_await asio::async_read(Socket, asio::buffer(Append, Consume), asio::use_awaitable);
                Used += Consume;
                Total += Consume;
                if (End == std::string_view::npos)
                    continue;
                const auto Status = HttpStatus({Header.data(), Used});
                if (Status >= 200 && Status < 300)
                    co_return;
                if (Status == 407)
                    throw ProxyError(ProxyFailure::Authentication, Status);
                if (Status >= 300)
                    throw ProxyError(ProxyFailure::Denied, Status);
                if (Status == 101 || ++Informational > 4)
                    throw ProxyError(ProxyFailure::Protocol);
                Used = 0;
            }
            throw ProxyError(ProxyFailure::Protocol);
        }

        asio::awaitable<void> SocksConnect(Tcp::socket& Socket, Address Target, const ProxySettings& Proxy)
        {
            const std::uint8_t Method = Proxy.User.empty() ? 0 : 2;
            const std::array<std::uint8_t, 3> Greeting{5, 1, Method};
            co_await asio::async_write(Socket, asio::buffer(Greeting), asio::use_awaitable);
            std::array<std::uint8_t, 2> Selection{};
            co_await asio::async_read(Socket, asio::buffer(Selection), asio::use_awaitable);
            if (Selection[0] != 5)
                throw ProxyError(ProxyFailure::Protocol);
            if (Selection[1] != Method)
                throw ProxyError(ProxyFailure::Authentication);
            if (Method == 2)
            {
                Bytes Auth{1, static_cast<std::uint8_t>(Proxy.User.size())};
                Auth.insert(Auth.end(), Proxy.User.begin(), Proxy.User.end());
                Auth.push_back(static_cast<std::uint8_t>(Proxy.Password.size()));
                Auth.insert(Auth.end(), Proxy.Password.begin(), Proxy.Password.end());
                co_await asio::async_write(Socket, asio::buffer(Auth), asio::use_awaitable);
                co_await asio::async_read(Socket, asio::buffer(Selection), asio::use_awaitable);
                if (Selection[0] != 1)
                    throw ProxyError(ProxyFailure::Protocol);
                if (Selection[1] != 0)
                    throw ProxyError(ProxyFailure::Authentication);
            }
            const auto Ip = asio::ip::address_v4(Target.Ip.Value).to_bytes();
            const std::array<std::uint8_t, 10> Command{5, 1, 0, 1, Ip[0], Ip[1], Ip[2], Ip[3],
                static_cast<std::uint8_t>(Target.Port >> 8), static_cast<std::uint8_t>(Target.Port)};
            co_await asio::async_write(Socket, asio::buffer(Command), asio::use_awaitable);
            std::array<std::uint8_t, 4> Reply{};
            co_await asio::async_read(Socket, asio::buffer(Reply), asio::use_awaitable);
            if (Reply[0] != 5 || Reply[2] != 0 || Reply[1] > 8 ||
                (Reply[3] != 1 && Reply[3] != 3 && Reply[3] != 4))
                throw ProxyError(ProxyFailure::Protocol);
            if (Reply[1] != 0)
                throw ProxyError(ProxyFailure::Denied, Reply[1]);
            std::size_t AddressSize = Reply[3] == 1 ? 4 : 16;
            if (Reply[3] == 3)
            {
                std::uint8_t Size = 0;
                co_await asio::async_read(Socket, asio::buffer(&Size, 1), asio::use_awaitable);
                if (!Size)
                    throw ProxyError(ProxyFailure::Protocol);
                AddressSize = Size;
            }
            std::array<char, 255 + 2> Bound;
            co_await asio::async_read(Socket, asio::buffer(Bound.data(), AddressSize + 2),
                asio::use_awaitable);
            if (Reply[3] == 3 && !DnsName({Bound.data(), AddressSize}))
                throw ProxyError(ProxyFailure::Protocol);
        }

    } // namespace

    std::string_view ProxyTypeName(ProxyType Type)
    {
        switch (Type)
        {
        case ProxyType::None:
            return "none";
        case ProxyType::HttpConnect:
            return "http";
        case ProxyType::Socks5:
            return "socks5";
        }
        throw ProxyError(ProxyFailure::Configuration);
    }

    ProxyType ParseProxyType(std::string_view Name)
    {
        for (auto Type : {ProxyType::None, ProxyType::HttpConnect, ProxyType::Socks5})
        {
            if (ProxyTypeName(Type) == Name)
                return Type;
        }
        throw ProxyError(ProxyFailure::Configuration);
    }

    void ValidateProxy(const ProxySettings& Proxy)
    {
        if (Proxy.Type == ProxyType::None && Proxy.Host.empty() && !Proxy.Port && Proxy.User.empty() &&
            Proxy.Password.empty())
            return;
        ProxyTypeName(Proxy.Type);
        if (!ValidProxyHost(Proxy.Host) || !Proxy.Port || Proxy.Port > 65535 || !ValidSecret(Proxy.User) ||
            !ValidSecret(Proxy.Password) || (Proxy.User.empty() && !Proxy.Password.empty()) ||
            (Proxy.Type == ProxyType::Socks5 && !Proxy.User.empty() && Proxy.Password.empty()) ||
            (Proxy.Type == ProxyType::HttpConnect && Proxy.User.find(':') != Proxy.User.npos))
            throw ProxyError(ProxyFailure::Configuration);
    }

    const char* ProxyFailureText(ProxyFailure Failure) noexcept
    {
        switch (Failure)
        {
        case ProxyFailure::None:
            return "";
        case ProxyFailure::Configuration:
            return "invalid proxy settings";
        case ProxyFailure::Resolve:
            return "could not resolve proxy address";
        case ProxyFailure::Connect:
            return "could not connect to proxy";
        case ProxyFailure::Authentication:
            return "proxy authentication failed";
        case ProxyFailure::Denied:
            return "proxy declined tunnel";
        case ProxyFailure::Protocol:
            return "invalid proxy reply";
        case ProxyFailure::Transport:
            return "proxy transport failed during negotiation";
        case ProxyFailure::Timeout:
            return "proxy connection timed out";
        case ProxyFailure::Cancelled:
            return "proxy connection cancelled";
        }
        return "proxy error";
    }

    ProxyError::ProxyError(ProxyFailure Failure, unsigned ReplyCode)
        : ProtocolError(std::string(ProxyFailureText(Failure)) +
              (ReplyCode ? " (" + std::to_string(ReplyCode) + ")" : "")),
          Reason(Failure)
    {
    }

    struct ProxyDial::Attempt : std::enable_shared_from_this<Attempt>
    {
        Attempt(Tcp::socket& Socket, Clock::time_point Expiry)
            : Socket(Socket), Timer(Socket.get_executor(), Expiry), Wake(Socket.get_executor(), Expiry)
        {
        }

        void CloseCandidates()
        {
            boost::system::error_code Ignored;
            for (const auto& Candidate : Connecting)
                Candidate->close(Ignored);
        }

        void Stop(ProxyFailure Reason)
        {
            if (Stopped != ProxyFailure::None)
                return;
            Stopped = Reason;
            if (Lookup)
                Lookup->Resolver.cancel();
            Wake.cancel();
            CloseCandidates();
            boost::system::error_code Ignored;
            Socket.close(Ignored);
        }

        void CheckDeadline()
        {
            if (Clock::now() >= Timer.expiry())
                Stop(ProxyFailure::Timeout);
            if (Stopped != ProxyFailure::None)
                throw ProxyError(Stopped);
        }

        struct NameLookup
        {
            explicit NameLookup(asio::any_io_executor Executor) : Resolver(Executor)
            {
            }

            Tcp::resolver Resolver;
            boost::system::error_code Error;
            std::optional<Tcp::resolver::results_type> Results;
        };

        asio::awaitable<std::vector<Tcp::endpoint>> Endpoints(const ProxySettings& Proxy, bool Ipv4Only)
        {
            const auto Port = static_cast<std::uint16_t>(Proxy.Port);
            if (auto Ip = LiteralAddress(Proxy.Host))
                co_return std::vector<Tcp::endpoint>{{*Ip, Port}};
            Lookup = std::make_unique<NameLookup>(Socket.get_executor());
            // An OS name lookup can outlive resolver.cancel(). Wake the dial immediately
            // and let a late resolver completion discard its results through the weak ref.
            Lookup->Resolver.async_resolve(Proxy.Host, std::to_string(Port), Tcp::resolver::numeric_service,
                [Weak = weak_from_this()](boost::system::error_code Ec, Tcp::resolver::results_type Results)
                {
                    if (auto Attempt = Weak.lock())
                    {
                        Attempt->Lookup->Error = Ec;
                        Attempt->Lookup->Results = std::move(Results);
                        Attempt->Wake.cancel();
                    }
                });
            boost::system::error_code Ignored;
            co_await Wake.async_wait(asio::redirect_error(asio::use_awaitable, Ignored));
            CheckDeadline();
            if (!Lookup->Results)
                throw ProxyError(ProxyFailure::Cancelled);
            if (Lookup->Error)
                throw ProxyError(ProxyFailure::Resolve);
            std::vector<Tcp::endpoint> Addresses;
            for (const auto& Entry : *Lookup->Results)
            {
                const auto Ep = Entry.endpoint();
                if ((Ipv4Only && !Ep.address().is_v4()) || !UsableAddress(Ep.address()))
                    continue;
                if (std::ranges::find(Addresses, Ep) == Addresses.end())
                    Addresses.push_back(Ep);
                if (Addresses.size() == 16)
                    break;
            }
            if (Addresses.empty())
                throw ProxyError(ProxyFailure::Resolve);
            const auto OtherFamily = std::ranges::find_if(Addresses,
                [&](const auto& Ep) { return Ep.protocol() != Addresses.front().protocol(); });
            if (OtherFamily != Addresses.end())
                std::rotate(Addresses.begin() + 1, OtherFamily, OtherFamily + 1);
            co_return Addresses;
        }

        void StartCandidate(const Tcp::endpoint& Ep, std::optional<IPv4> Local)
        {
            auto Candidate = std::make_shared<Tcp::socket>(Socket.get_executor());
            boost::system::error_code Error;
            Candidate->open(Ep.protocol(), Error);
            if (!Error && Local && Local->Value)
                Candidate->bind({asio::ip::address_v4(Local->Value), 0}, Error);
            if (Error)
                return;
            Connecting.push_back(Candidate);
            ++Pending;
            Candidate->async_connect(Ep,
                [Weak = weak_from_this(), Candidate](boost::system::error_code Ec)
                {
                    if (auto Self = Weak.lock())
                    {
                        --Self->Pending;
                        if (!Ec && !Self->Winner && Self->Stopped == ProxyFailure::None)
                            Self->Winner = Candidate;
                        else
                        {
                            boost::system::error_code Ignored;
                            Candidate->close(Ignored);
                        }
                        Self->Wake.cancel();
                    }
                });
        }

        asio::awaitable<void> ConnectProxy(std::optional<IPv4> Local, const ProxySettings& Proxy)
        {
            const bool Ipv4Only = Local && Local->Value;
            const auto Candidates = co_await Endpoints(Proxy, Ipv4Only);
            std::size_t Next = 0;
            auto NextLaunch = Clock::now();
            while (!Winner)
            {
                CheckDeadline();
                if (Next < Candidates.size() && (!Pending || Clock::now() >= NextLaunch))
                {
                    const auto& Ep = Candidates[Next++];
                    if (Ipv4Only && !Ep.address().is_v4())
                        continue;
                    StartCandidate(Ep, Local);
                    NextLaunch = Clock::now() + std::chrono::milliseconds(250);
                    continue;
                }
                if (!Pending)
                    throw ProxyError(ProxyFailure::Connect);
                // Stagger TCP only. Send credentials and CONNECT exactly once, on the winner.
                Wake.expires_at(
                    Next < Candidates.size() ? std::min(NextLaunch, Timer.expiry()) : Timer.expiry());
                boost::system::error_code Ignored;
                co_await Wake.async_wait(asio::redirect_error(asio::use_awaitable, Ignored));
            }
            CheckDeadline();
            Socket = std::move(*Winner);
            CloseCandidates();
        }

        Tcp::socket& Socket;
        asio::steady_timer Timer;
        asio::steady_timer Wake;
        std::unique_ptr<NameLookup> Lookup;
        std::vector<std::shared_ptr<Tcp::socket>> Connecting;
        std::shared_ptr<Tcp::socket> Winner;
        unsigned Pending = 0;
        ProxyFailure Stopped = ProxyFailure::None;
    };

    asio::awaitable<void> ProxyDial::Connect(std::optional<IPv4> Local, Address Target, ProxySettings Proxy,
        Clock::time_point Deadline)
    {
        ValidateProxy(Proxy);
        if (Proxy.Type == ProxyType::None || !Target.Port ||
            !UsableAddress(asio::ip::address_v4(Target.Ip.Value)) || Socket.is_open() || !Active.expired())
            throw ProxyError(ProxyFailure::Configuration);
        auto Connection = std::make_shared<Attempt>(Socket, Deadline);
        Active = Connection;
        Connection->Timer.async_wait(
            [Weak = Active](boost::system::error_code Error)
            {
                if (!Error)
                    if (auto Attempt = Weak.lock())
                        Attempt->Stop(ProxyFailure::Timeout);
            });
        try
        {
            Connection->CheckDeadline();
            co_await Connection->ConnectProxy(Local, Proxy);
            if (Proxy.Type == ProxyType::HttpConnect)
                co_await HttpConnect(Socket, Target, Proxy);
            else
                co_await SocksConnect(Socket, Target, Proxy);
            Connection->CheckDeadline();
        }
        catch (const boost::system::system_error& Error)
        {
            Connection->CheckDeadline();
            const auto Failure = Error.code() == asio::error::operation_aborted ? ProxyFailure::Cancelled
                                                                                : ProxyFailure::Transport;
            Connection->Stop(Failure);
            throw ProxyError(Failure);
        }
        catch (...)
        {
            Connection->Stop(ProxyFailure::Transport);
            throw;
        }
    }

    void ProxyDial::Cancel()
    {
        if (auto Attempt = Active.lock())
            Attempt->Stop(ProxyFailure::Cancelled);
    }

} // namespace lr
