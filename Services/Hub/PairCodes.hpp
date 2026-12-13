#pragma once

#include <chrono>
#include <string>
#include <unordered_map>

namespace hub
{

    class PairCodeIndex
    {
    public:
        using Clock = std::chrono::steady_clock;

        template <class Generator>
        std::string Reserve(const std::string& Issuer, Clock::time_point Now, Clock::time_point Expiry,
            Generator Generate)
        {
            if (Entries.size() >= 4096)
                Prune(Now);
            if (Entries.size() >= 4096)
                return {};
            for (unsigned Attempt = 0; Attempt < 16; ++Attempt)
            {
                auto Code = Generate();
                const auto Entry = Entries.find(Code);
                if (Entry != Entries.end() && Now < Entry->second.Expiry)
                    continue;
                Entries.insert_or_assign(Code, Reservation{Issuer, Expiry});
                return Code;
            }
            return {};
        }

        const std::string* Find(const std::string& Code, Clock::time_point Now) const
        {
            const auto Entry = Entries.find(Code);
            if (Entry == Entries.end() || Entry->second.Issuer.empty() || Now >= Entry->second.Expiry)
                return nullptr;
            return &Entry->second.Issuer;
        }

        void Retire(const std::string& Code, Clock::time_point Expiry)
        {
            const auto Entry = Entries.find(Code);
            if (Entry != Entries.end() && Entry->second.Expiry == Expiry)
                Entry->second.Issuer.clear();
        }

        void Prune(Clock::time_point Now)
        {
            std::erase_if(Entries, [Now](const auto& Entry) { return Now >= Entry.second.Expiry; });
        }

    private:
        // Keep a consumed or cancelled code reserved until its original expiry.
        struct Reservation
        {
            std::string Issuer;
            Clock::time_point Expiry;
        };

        std::unordered_map<std::string, Reservation> Entries;
    };

} // namespace hub
