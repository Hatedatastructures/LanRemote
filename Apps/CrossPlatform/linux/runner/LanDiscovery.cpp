#include "LanDiscovery.hpp"

#include "Lan.hpp"

#include <avahi-client/client.h>
#include <avahi-client/lookup.h>
#include <avahi-common/malloc.h>
#include <avahi-glib/glib-watch.h>

#include <map>
#include <tuple>

namespace lanremote
{
    namespace
    {

        constexpr char ServiceType[] = "_lanremote._tcp";
        constexpr auto Multicast = static_cast<AvahiLookupFlags>(AVAHI_LOOKUP_USE_MULTICAST);
        using Instance = std::tuple<AvahiIfIndex, std::string, std::string>;

        std::string Property(AvahiStringList* Records, const char* Field, std::string_view Fallback)
        {
            auto* Record = Records ? avahi_string_list_find(Records, Field) : nullptr;
            char* Raw = nullptr;
            std::size_t Size = 0;
            if (Record && avahi_string_list_get_pair(Record, nullptr, &Raw, &Size) == 0)
            {
                std::unique_ptr<char, decltype(&avahi_free)> Value(Raw, avahi_free);
                if (Value && Size && Size <= 96)
                    return lr::CleanName(std::string_view(Value.get(), Size));
            }
            return lr::CleanName(Fallback);
        }

    } // namespace

    struct LanDiscovery::State
    {
        struct Entry
        {
            AvahiServiceResolver* Resolver = nullptr;
            std::optional<DiscoveredDevice> Device;
        };

        explicit State(std::function<void()> Callback) : Changed(std::move(Callback))
        {
        }

        ~State()
        {
            Clear();
            if (Client)
                avahi_client_free(Client);
            if (Poll)
                avahi_glib_poll_free(Poll);
        }

        void Clear()
        {
            for (const auto& [Unused, DiscoveryEntry] : Entries)
                if (DiscoveryEntry.Resolver)
                    avahi_service_resolver_free(DiscoveryEntry.Resolver);
            Entries.clear();
            if (Browser)
                avahi_service_browser_free(Browser);
            Browser = nullptr;
        }

        void Start()
        {
            if (Client && !Failed && Browser)
                return;
            Clear();
            if (Client)
                avahi_client_free(Client);
            Client = nullptr;
            Failed = false;
            if (!Poll)
                Poll = avahi_glib_poll_new(nullptr, G_PRIORITY_DEFAULT);
            if (Poll)
                Client = avahi_client_new(avahi_glib_poll_get(Poll), AVAHI_CLIENT_NO_FAIL, ClientEvent, this,
                    nullptr);
        }

        static void ClientEvent(AvahiClient* Source, AvahiClientState Event, void* Data) noexcept
        {
            auto& Self = *static_cast<State*>(Data);
            try
            {
                if (Event == AVAHI_CLIENT_S_RUNNING && !Self.Browser)
                    Self.Browser = avahi_service_browser_new(Source, AVAHI_IF_UNSPEC, AVAHI_PROTO_INET,
                        ServiceType, "local", Multicast, BrowserEvent, Data);
                if (Event == AVAHI_CLIENT_FAILURE)
                {
                    Self.Failed = true;
                    Self.Clear();
                    Self.Changed();
                }
            }
            catch (...)
            {
            }
        }

        static void BrowserEvent(AvahiServiceBrowser* Source, AvahiIfIndex Net, AvahiProtocol Protocol,
            AvahiBrowserEvent Event, const char* Name, const char* Type, const char* Domain,
            AvahiLookupResultFlags, void* Data) noexcept
        {
            auto& Self = *static_cast<State*>(Data);
            try
            {
                if (!Name || !Domain || !Type || Protocol != AVAHI_PROTO_INET ||
                    std::string_view(Type) != ServiceType)
                    return;
                const Instance Key{Net, Name, Domain};
                auto Existing = Self.Entries.find(Key);
                if (Event == AVAHI_BROWSER_REMOVE && Existing != Self.Entries.end())
                {
                    if (Existing->second.Resolver)
                        avahi_service_resolver_free(Existing->second.Resolver);
                    Self.Entries.erase(Existing);
                    Self.Changed();
                }
                else if (Event == AVAHI_BROWSER_NEW && Existing == Self.Entries.end() &&
                    Self.Entries.size() < 64)
                {
                    auto& Entry = Self.Entries[Key];
                    Entry.Resolver = avahi_service_resolver_new(avahi_service_browser_get_client(Source), Net,
                        Protocol, Name, Type, Domain, AVAHI_PROTO_INET, Multicast, ResolverEvent, Data);
                    if (!Entry.Resolver)
                        Self.Entries.erase(Key);
                }
            }
            catch (...)
            {
            }
        }

        static void ResolverEvent(AvahiServiceResolver*, AvahiIfIndex Net, AvahiProtocol,
            AvahiResolverEvent Event, const char* Name, const char*, const char* Domain, const char*,
            const AvahiAddress* Address, std::uint16_t Port, AvahiStringList* Txt, AvahiLookupResultFlags,
            void* Data) noexcept
        {
            auto& Self = *static_cast<State*>(Data);
            try
            {
                if (!Name || !Domain)
                    return;
                auto Found = Self.Entries.find({Net, Name, Domain});
                if (Found == Self.Entries.end())
                    return;
                Found->second.Device.reset();
                if (Event == AVAHI_RESOLVER_FOUND && Port == lr::ControlPort && Address &&
                    Address->proto == AVAHI_PROTO_INET)
                {
                    char Value[AVAHI_ADDRESS_STR_MAX]{};
                    const auto Ip = lr::IPv4::Parse(avahi_address_snprint(Value, sizeof(Value), Address));
                    if (Ip && LocalAddress(*Ip))
                        Found->second.Device = DiscoveredDevice{{*Ip, Port}, Property(Txt, "name", Name),
                            Property(Txt, "system", "局域网设备")};
                }
                Self.Changed();
            }
            catch (...)
            {
            }
        }

        std::function<void()> Changed;
        std::map<Instance, Entry> Entries;
        AvahiGLibPoll* Poll = nullptr;
        AvahiClient* Client = nullptr;
        AvahiServiceBrowser* Browser = nullptr;
        bool Failed = false;
    };

    LanDiscovery::LanDiscovery(std::function<void()> Changed)
        : Implementation(std::make_unique<State>(std::move(Changed)))
    {
        Refresh();
    }

    LanDiscovery::~LanDiscovery() = default;

    void LanDiscovery::Refresh()
    {
        Implementation->Start();
    }

    std::vector<DiscoveredDevice> LanDiscovery::Devices() const
    {
        std::vector<DiscoveredDevice> Result;
        for (const auto& [Unused, DiscoveryEntry] : Implementation->Entries)
            if (DiscoveryEntry.Device)
                Result.push_back(*DiscoveryEntry.Device);
        return Result;
    }

} // namespace lanremote
