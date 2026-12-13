#include <LanRemote/Signaling/HubWorkspace.hpp>

#include <algorithm>
#include <charconv>
#include <sstream>

namespace lr
{
    namespace
    {
        bool Alphanumeric(char Character)
        {
            return (Character >= 'a' && Character <= 'z') || (Character >= '0' && Character <= '9');
        }

        int Nibble(char Character)
        {
            if (Character >= '0' && Character <= '9')
                return Character - '0';
            if (Character >= 'a' && Character <= 'f')
                return Character - 'a' + 10;
            return -1;
        }

        unsigned Seconds(std::string_view Field, unsigned Limit)
        {
            unsigned Result{};
            const auto Parsed = std::from_chars(Field.data(), Field.data() + Field.size(), Result);
            if (Parsed.ec != std::errc{} || Parsed.ptr != Field.data() + Field.size() || Result < 1 ||
                Result > Limit)
                throw ProtocolError("invalid account service lifetime");
            return Result;
        }
    } // namespace

    bool ValidAccountName(std::string_view Name)
    {
        return Name.size() >= 3 && Name.size() <= 64 && Alphanumeric(Name.front()) &&
            std::ranges::all_of(Name,
                [](char C) { return Alphanumeric(C) || C == '.' || C == '_' || C == '-'; });
    }

    std::string WireHex(std::string_view Value)
    {
        constexpr std::string_view Digits = "0123456789abcdef";
        std::string Encoded;
        Encoded.reserve(Value.size() * 2);
        for (const unsigned char C : Value)
        {
            Encoded.push_back(Digits[C >> 4]);
            Encoded.push_back(Digits[C & 15]);
        }
        return Encoded;
    }

    std::string DecodeWireHex(std::string_view Value)
    {
        if (Value.empty() || Value.size() % 2 || Value.size() > 192)
            throw ProtocolError("invalid account service field");
        std::string Output;
        Output.reserve(Value.size() / 2);
        for (std::size_t I = 0; I < Value.size(); I += 2)
        {
            const auto High = Nibble(Value[I]), Low = Nibble(Value[I + 1]);
            if (High < 0 || Low < 0)
                throw ProtocolError("invalid account service field");
            Output.push_back(static_cast<char>((High << 4) | Low));
        }
        return Output;
    }

    std::vector<std::string> HubFields(std::string_view Frame)
    {
        std::istringstream Input{std::string(Frame)};
        std::vector<std::string> Fields;
        for (std::string Field; Input >> Field;)
            Fields.push_back(std::move(Field));
        return Fields;
    }

    HubAuth DecodeHubAuth(std::string_view Frame)
    {
        if (Frame == "ERR denied")
            throw ProtocolError("account credentials or invitation rejected");
        if (Frame.starts_with("ERR "))
            CheckHubReply(Frame, "AUTH");
        const auto Fields = HubFields(Frame);
        if (Fields.size() != 5 || Fields[0] != "AUTH")
            throw ProtocolError("invalid account service authorization");
        const auto Access = Unhex(Fields[1]), Refresh = Unhex(Fields[2]);
        if (!Access || !Refresh || Access == Refresh)
            throw ProtocolError("invalid account service token");
        const auto Lifetime = std::chrono::seconds(Seconds(Fields[3], 86400));
        if (std::chrono::seconds(Seconds(Fields[4], 90 * 86400)) < Lifetime)
            throw ProtocolError("invalid account service lifetime");
        return {*Access, *Refresh,
            Clock::now() + Lifetime - std::min(std::chrono::seconds(60), Lifetime / 4)};
    }

    AccountDevice DecodeHubDevice(std::string_view Frame)
    {
        const auto Fields = HubFields(Frame);
        if (Fields.size() != 4 || Fields[0] != "DEVICE" || (Fields[3] != "online" && Fields[3] != "offline"))
            throw ProtocolError("invalid account device directory");
        auto Id = Unhex(Fields[1]);
        auto Name = DecodeWireHex(Fields[2]);
        if (!Id || Name.size() > 48 || CleanName(Name) != Name)
            throw ProtocolError("invalid account device identity");
        return {*Id, std::move(Name), Fields[3] == "online"};
    }

    Digest DecodeHubRoute(std::string_view Frame, const Digest& Peer, std::optional<Digest> Ticket)
    {
        if (Frame.starts_with("ERR "))
            CheckHubReply(Frame, "OK");
        const auto Fields = HubFields(Frame);
        if (Fields.size() != 3 || Fields[0] != "OK")
            throw ProtocolError("invalid account service route");
        const auto ReceivedTicket = Unhex(Fields[1]), ReceivedPeer = Unhex(Fields[2]);
        if (!ReceivedTicket || !ReceivedPeer || *ReceivedPeer != Peer ||
            (Ticket && *ReceivedTicket != *Ticket))
            throw ProtocolError("account service route identity mismatch");
        return *ReceivedTicket;
    }

} // namespace lr
