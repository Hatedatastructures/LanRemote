#include "Profile.hpp"

#include <libsecret/secret.h>

#include <memory>
#include <stdexcept>

namespace lanremote
{
    namespace
    {

        const SecretSchema Schema = []
        {
            SecretSchema Result{};
            Result.name = "com.lanremote.viewer.Profile";
            Result.flags = SECRET_SCHEMA_NONE;
            Result.attributes[0] = {"slot", SECRET_SCHEMA_ATTRIBUTE_STRING};
            return Result;
        }();

        SecretValue* Encode(const lr::Identity& Identity, const std::vector<lr::Peer>& Peers)
        {
            const auto Trust = lr::EncodePeers(Peers);
            auto* Bytes = g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, Trust.data(), Trust.size(), 1);
            g_autoptr(GVariant) Record = g_variant_ref_sink(g_variant_new("(ss@ay)",
                Identity.CertificatePem.c_str(), Identity.PrivateKeyPem.c_str(), Bytes));
            return secret_value_new(static_cast<const char*>(g_variant_get_data(Record)),
                g_variant_get_size(Record), "application/octet-stream");
        }

        std::pair<lr::Identity, std::vector<lr::Peer>> Decode(SecretValue* Value)
        {
            gsize Length = 0;
            const auto* Data = secret_value_get(Value, &Length);
            if (!Data || Length == 0 || Length > 128 * 1024)
                throw std::runtime_error("钥匙环中的 LanRemote 身份记录长度无效。");
            g_autoptr(GVariant) Record = g_variant_ref_sink(
                g_variant_new_from_data(G_VARIANT_TYPE("(ssay)"), Data, Length, FALSE, nullptr, nullptr));
            if (!g_variant_is_normal_form(Record))
                throw std::runtime_error("钥匙环中的 LanRemote 身份记录已损坏。");
            const char* Certificate = nullptr;
            const char* Key = nullptr;
            g_autoptr(GVariant) Trust = nullptr;
            g_variant_get(Record, "(&s&s@ay)", &Certificate, &Key, &Trust);
            const auto* Peers =
                static_cast<const std::uint8_t*>(g_variant_get_fixed_array(Trust, &Length, 1));
            return {lr::RestoreIdentity(Certificate, Key), lr::DecodePeers({Peers, Length})};
        }

        SecretItem* FindItem(GHashTable* Attributes, GCancellable* Cancel, GError** Error)
        {
            auto Flags = static_cast<SecretSearchFlags>(
                SECRET_SEARCH_ALL | SECRET_SEARCH_UNLOCK | SECRET_SEARCH_LOAD_SECRETS);
            GList* Items = secret_service_search_sync(nullptr, &Schema, Attributes, Flags, Cancel, Error);
            if (!Items)
                return nullptr;
            if (Items->next)
            {
                g_list_free_full(Items, g_object_unref);
                throw std::runtime_error("用户钥匙环中有多条 LanRemote 主控身份记录，请先核对。");
            }
            auto* Item = SECRET_ITEM(Items->data);
            g_list_free(Items); // Transfer the returned item reference to the caller.
            return Item;
        }

        Profile Temporary(const std::string& Name, GCancellable* Cancel)
        {
            if (g_cancellable_is_cancelled(Cancel))
                throw std::runtime_error("已取消读取钥匙环。");
            return {lr::CreateIdentity(Name), {}, [](const std::vector<lr::Peer>&) {}, false};
        }

    } // namespace

    Profile LoadProfile(const std::string& Name, GCancellable* Cancel)
    {
        g_autoptr(GHashTable) Attributes =
            secret_attributes_build(&Schema, "slot", "linux-viewer-v1", nullptr);
        g_autoptr(GError) Error = nullptr;
        g_autoptr(SecretItem) Item = FindItem(Attributes, Cancel, &Error);
        if (Error)
            return Temporary(Name, Cancel);
        if (!Item)
        {
            auto Identity = lr::CreateIdentity(Name);
            g_autoptr(SecretValue) Initial = Encode(Identity, {});
            if (!secret_service_store_sync(nullptr, &Schema, Attributes, SECRET_COLLECTION_DEFAULT,
                    "LanRemote Linux 主控", Initial, Cancel, &Error))
                return Temporary(Name, Cancel);
            Item = FindItem(Attributes, Cancel, &Error);
            if (Error || !Item)
                return Temporary(Name, Cancel);
        }
        // A locked item also matches the search. Never replace it with a new identity.
        g_autoptr(SecretValue) Value = secret_item_get_secret(Item);
        if (!Value)
            return Temporary(Name, Cancel);
        auto [Identity, Peers] = Decode(Value);
        auto Entry = std::shared_ptr<SecretItem>(g_steal_pointer(&Item), g_object_unref);
        auto Token = std::shared_ptr<GCancellable>(G_CANCELLABLE(g_object_ref(Cancel)), g_object_unref);
        auto Persist = [Entry, Token, Identity](const std::vector<lr::Peer>& Updated)
        {
            g_autoptr(SecretValue) Replacement = Encode(Identity, Updated);
            g_autoptr(GError) Failure = nullptr;
            if (!secret_item_set_secret_sync(Entry.get(), Replacement, Token.get(), &Failure))
                throw std::runtime_error("无法保存信任变更，请检查当前用户的钥匙环后重试。");
        };
        return {std::move(Identity), std::move(Peers), std::move(Persist), true};
    }

} // namespace lanremote
