#include <LanRemote/Core/Pairing.hpp>
#include <LanRemote/Core/Detail/ProtocolInternal.hpp>
#include <LanRemote/Core/Detail/WireCodec.hpp>

#include <algorithm>
#include <limits>
#include <utility>

namespace lr
{
    namespace
    {
        constexpr std::array<std::uint8_t, 4> DatedPairTag{'L', 'R', 'P', 1};
    } // namespace

    auto PairCode::Str() const
        -> std::string
    {
        std::string_view Prefix = "LR1:";
        if (HubCertificate)
        {
            Prefix = "LR2:";
        }
        auto Code = std::string(Prefix) + Address.Ip.Str() + ":" + std::to_string(Address.Port) + ":" +
                    Hex(Fingerprint) + ":";
        if (HubCertificate)
        {
            Code += Hex(*HubCertificate);
            Code += ':';
        }
        Code += Hex(Token);
        return Code;
    }

    auto PairCode::Parse(std::string_view Code)
        -> std::optional<PairCode>
    {
        const bool ViaHub = Code.starts_with("LR2:");
        std::size_t MaxCodeBytes = 160;
        if (ViaHub)
        {
            MaxCodeBytes = 240;
        }
        if (Code.size() > MaxCodeBytes || (!ViaHub && !Code.starts_with("LR1:")))
        {
            return {};
        }
        Code.remove_prefix(4);
        const auto Address = detail::TakeField(Code, ':');
        const auto Port = detail::TakeField(Code, ':');
        const auto Fingerprint = detail::TakeField(Code, ':');
        if (!Address || !Port || !Fingerprint)
        {
            return {};
        }
        auto Ip = IPv4::Parse(*Address);
        const auto PortNumber = detail::ParseUnsigned<std::uint16_t>(*Port);
        auto Id = Unhex(*Fingerprint);
        std::optional<Digest> Hub;
        if (ViaHub)
        {
            const auto Value = detail::TakeField(Code, ':');
            if (!Value || !(Hub = Unhex(*Value)))
            {
                return {};
            }
        }
        auto Token = Unhex(Code);
        if (!Ip || !PortNumber || *PortNumber == 0 || !Id || !Token)
        {
            return {};
        }
        return PairCode{{*Ip, *PortNumber}, *Id, *Token, Hub};
    }

    auto RelayConnectionCode::Parse(std::string_view Code)
        -> std::optional<RelayConnectionCode>
    {
        const auto Start = Code.find_first_not_of(" \t\r\n");
        if (Start == Code.npos)
        {
            return {};
        }
        Code = Code.substr(Start, Code.find_last_not_of(" \t\r\n") - Start + 1);
        const auto Version = detail::TakeField(Code, ':');
        if (!Version || (*Version != "LRH1" && *Version != "LRH2") || Code.size() > 160)
        {
            return {};
        }
        const auto AddressText = detail::TakeField(Code, ':');
        const auto PortText = detail::TakeField(Code, ':');
        if (!AddressText || !PortText)
        {
            return {};
        }
        const auto Ip = IPv4::Parse(*AddressText);
        const auto Port = detail::ParseUnsigned<std::uint16_t>(*PortText);
        if (!Ip || !Port || !*Port)
        {
            return {};
        }
        if (*Version == "LRH1")
        {
            const auto Pin = Unhex(Code);
            if (Pin)
            {
                return RelayConnectionCode{{*Ip, *Port}, *Pin, {}};
            }
            return {};
        }
        const auto PinText = detail::TakeField(Code, ':');
        if (!PinText)
        {
            return {};
        }
        const auto Pin = Unhex(*PinText);
        const auto Invite = Unhex(Code);
        if (!Pin || !Invite)
        {
            return {};
        }
        return RelayConnectionCode{{*Ip, *Port}, *Pin, Invite};
    }

    auto DatedPairToken(Digest Random, std::chrono::sys_seconds Deadline)
        -> Digest
    {
        const auto Seconds = Deadline.time_since_epoch().count();
        if (Seconds < 0 || Seconds > std::numeric_limits<std::uint32_t>::max())
        {
            return Random;
        }
        std::ranges::copy(DatedPairTag, Random.begin());
        for (unsigned Index = 0; Index < 4; ++Index)
        {
            Random[4 + Index] = static_cast<std::uint8_t>(Seconds >> (24 - Index * 8));
        }
        // 保留其余 192 个随机位。旧端仍把完整 32 字节当作不透明数据。
        return Random;
    }

    auto PairTokenDeadline(const Digest& Token)
        -> std::optional<std::chrono::sys_seconds>
    {
        if (!std::ranges::equal(DatedPairTag, std::span(Token).first<4>()))
        {
            return {};
        }
        std::uint32_t Seconds = 0;
        for (const auto Byte : std::span(Token).subspan<4, 4>())
        {
            Seconds = (Seconds << 8) | Byte;
        }
        return std::chrono::sys_seconds(std::chrono::seconds(Seconds));
    }

    auto PairingWindow::Open(Digest NewToken, Clock::time_point Deadline, bool Reusable)
        -> void
    {
        Token_ = NewToken;
        Expiry_ = Deadline;
        Reusable_ = Reusable;
    }

    auto PairingWindow::Close()
        -> void
    {
        Token_.reset();
        Reusable_ = false;
    }

    auto PairingWindow::Active(Clock::time_point Now) const
        -> bool
    {
        return Token_ && (Expiry_ == Clock::time_point::max() || Now < Expiry_);
    }

    auto PairingWindow::Consume(const Digest& Candidate, Clock::time_point Now)
        -> bool
    {
        if (!Active(Now))
        {
            return false;
        }
        unsigned Different = 0;
        for (std::size_t Index = 0; Index < Candidate.size(); ++Index)
        {
            Different |= (*Token_)[Index] ^ Candidate[Index];
        }
        if (Different != 0)
        {
            return false;
        }
        if (!Reusable_)
        {
            Close();
        }
        return true;
    }

    auto MakePairRequest(std::string_view Name, const Digest& Token)
        -> Bytes
    {
        detail::WireWriter Writer;
        Writer.WriteName(Name);
        Writer.WriteDigest(Token);
        return std::move(Writer).Finish();
    }

    auto ReadPairRequest(std::span<const std::uint8_t> Body)
        -> std::pair<std::string, Digest>
    {
        detail::WireReader Reader(Body);
        auto Name = Reader.ReadName();
        auto Token = Reader.ReadDigest();
        Reader.Finish();
        return {std::move(Name), Token};
    }

    auto MakePaired(std::string_view Name, std::uint16_t Port)
        -> Bytes
    {
        detail::WireWriter Writer;
        Writer.WriteName(Name);
        Writer.WriteU16(Port);
        return std::move(Writer).Finish();
    }

    auto ReadPaired(std::span<const std::uint8_t> Body)
        -> std::pair<std::string, std::uint16_t>
    {
        detail::WireReader Reader(Body);
        auto Name = Reader.ReadName();
        auto Port = static_cast<std::uint16_t>(Reader.ReadU16());
        Reader.Finish();
        if (Port == 0)
        {
            throw ProtocolError("invalid control port");
        }
        return {std::move(Name), Port};
    }

    auto EncodePeers(std::span<const Peer> Peers)
        -> Bytes
    {
        if (Peers.size() > 128)
        {
            throw ProtocolError("too many trusted devices");
        }
        detail::WireWriter Writer;
        const bool Hubs = std::ranges::any_of(Peers,
            [](const Peer& Entry)
            {
                return Entry.HubCertificate.has_value();
            });
        Writer.WriteU8(1u + detail::FlagBits(Hubs, 1u));
        Writer.WriteU8(static_cast<unsigned>(Peers.size()));
        for (const auto& Entry : Peers)
        {
            Writer.WriteDigest(Entry.Fingerprint);
            Writer.WriteName(Entry.Name);
            Writer.WriteU32(Entry.Address.Ip.Value);
            Writer.WriteU16(Entry.Address.Port);
            Writer.WriteU8(Entry.Direct);
            if (Hubs)
            {
                Writer.WriteU8(Entry.HubCertificate.has_value());
                if (Entry.HubCertificate)
                {
                    Writer.WriteDigest(*Entry.HubCertificate);
                }
            }
        }
        return std::move(Writer).Finish();
    }

    auto DecodePeers(std::span<const std::uint8_t> Storage)
        -> std::vector<Peer>
    {
        detail::WireReader Reader(Storage);
        const auto Version = Reader.ReadU8();
        if (Version != 1 && Version != 2)
        {
            throw ProtocolError("unknown trust store version");
        }
        const auto Count = Reader.ReadU8();
        if (Count > 128)
        {
            throw ProtocolError("too many trusted devices");
        }
        std::vector<Peer> Peers;
        Peers.reserve(Count);
        for (unsigned Index = 0; Index < Count; ++Index)
        {
            Peer Entry{Reader.ReadDigest(), Reader.ReadName(),
                {{Reader.ReadU32()}, static_cast<std::uint16_t>(Reader.ReadU16())}, Reader.ReadFlag()};
            if (Version == 2 && Reader.ReadFlag())
            {
                Entry.HubCertificate = Reader.ReadDigest();
            }
            if (!Entry.Address.Port ||
                std::ranges::find(Peers, Entry.Fingerprint, &Peer::Fingerprint) != Peers.end())
            {
                throw ProtocolError("invalid trust record");
            }
            Peers.push_back(std::move(Entry));
        }
        Reader.Finish();
        return Peers;
    }
} // namespace lr
