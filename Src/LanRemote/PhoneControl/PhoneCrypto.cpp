#include "PhoneWire.hpp"

#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <cstring>
#include <stdexcept>

namespace lr::phone::detail
{
    namespace
    {
        auto HmacSha256(std::span<const std::uint8_t> Key,
            std::initializer_list<std::span<const std::uint8_t>> Parts)
            -> Key32
        {
            std::vector<std::uint8_t> Data;
            std::size_t Total = 0;
            for (const auto P : Parts)
            {
                Total += P.size();
            }
            Data.reserve(Total);
            for (const auto P : Parts)
            {
                Data.insert(Data.end(), P.begin(), P.end());
            }
            Key32 Out{};
            unsigned int Len = 0;
            if (!HMAC(EVP_sha256(), Key.data(), static_cast<int>(Key.size()), Data.data(),
                    Data.size(), Out.data(), &Len) ||
                Len != Out.size())
            {
                throw std::runtime_error("HMAC-SHA256 failed");
            }
            return Out;
        }

        auto AsBytes(std::string_view Text) noexcept
            -> std::span<const std::uint8_t>
        {
            return {reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()};
        }

        auto BuildNonce(std::uint64_t Seq) noexcept
            -> std::array<std::uint8_t, 12>
        {
            std::array<std::uint8_t, 12> Nonce{};
            for (int i = 0; i < 8; ++i)
            {
                Nonce[4 + i] = static_cast<std::uint8_t>((Seq >> (56 - i * 8)) & 0xFFu);
            }
            return Nonce;
        }
    } // namespace

    struct EphemeralEcdh::Impl
    {
        EVP_PKEY* Key = nullptr;
        ~Impl()
        {
            if (Key)
            {
                EVP_PKEY_free(Key);
            }
        }
    };

    EphemeralEcdh::EphemeralEcdh()
        : Impl_(std::make_unique<Impl>())
    {
        EVP_PKEY_CTX* Ctx = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
        if (!Ctx)
        {
            throw std::runtime_error("ECDH context allocation failed");
        }
        const std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> Guard(Ctx, EVP_PKEY_CTX_free);
        OSSL_PARAM Params[2]{};
        Params[0] = OSSL_PARAM_construct_utf8_string(OSSL_PKEY_PARAM_GROUP_NAME,
            const_cast<char*>("prime256v1"), 0);
        Params[1] = OSSL_PARAM_construct_end();
        if (EVP_PKEY_keygen_init(Ctx) != 1 || EVP_PKEY_CTX_set_params(Ctx, Params) != 1 ||
            EVP_PKEY_generate(Ctx, &Impl_->Key) != 1 || !Impl_->Key)
        {
            throw std::runtime_error("ECDH P-256 key generation failed");
        }
    }

    EphemeralEcdh::~EphemeralEcdh() = default;

    auto EphemeralEcdh::PublicKey() const
        -> EcPub65
    {
        EcPub65 Pub{};
        std::size_t Len = 0;
        if (EVP_PKEY_get_octet_string_param(Impl_->Key, OSSL_PKEY_PARAM_PUB_KEY, Pub.data(), Pub.size(),
                &Len) != 1 ||
            Len != Pub.size() || Pub[0] != 0x04)
        {
            throw std::runtime_error("Failed to export uncompressed P-256 public key");
        }
        return Pub;
    }

    auto EphemeralEcdh::DeriveSharedSecret(const EcPub65& PeerPublic) const
        -> Key32
    {
        EVP_PKEY_CTX* FromCtx = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
        if (!FromCtx)
        {
            throw std::runtime_error("ECDH peer context failed");
        }
        const std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> FromGuard(
            FromCtx, EVP_PKEY_CTX_free);
        OSSL_PARAM Params[3]{};
        Params[0] = OSSL_PARAM_construct_utf8_string(OSSL_PKEY_PARAM_GROUP_NAME,
            const_cast<char*>("prime256v1"), 0);
        Params[1] = OSSL_PARAM_construct_octet_string(OSSL_PKEY_PARAM_PUB_KEY,
            const_cast<std::uint8_t*>(PeerPublic.data()), PeerPublic.size());
        Params[2] = OSSL_PARAM_construct_end();
        EVP_PKEY* PeerKey = nullptr;
        if (EVP_PKEY_fromdata_init(FromCtx) != 1 ||
            EVP_PKEY_fromdata(FromCtx, &PeerKey, EVP_PKEY_PUBLIC_KEY, Params) != 1 || !PeerKey)
        {
            throw std::runtime_error("Invalid peer P-256 public key");
        }
        const std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> PeerGuard(PeerKey, EVP_PKEY_free);

        EVP_PKEY_CTX* DeriveCtx = EVP_PKEY_CTX_new(Impl_->Key, nullptr);
        if (!DeriveCtx)
        {
            throw std::runtime_error("ECDH derive context failed");
        }
        const std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> DeriveGuard(
            DeriveCtx, EVP_PKEY_CTX_free);
        Key32 Shared{};
        std::size_t SecretLen = Shared.size();
        if (EVP_PKEY_derive_init(DeriveCtx) != 1 || EVP_PKEY_derive_set_peer(DeriveCtx, PeerKey) != 1 ||
            EVP_PKEY_derive(DeriveCtx, Shared.data(), &SecretLen) != 1 || SecretLen != Shared.size())
        {
            throw std::runtime_error("ECDH shared secret derivation failed");
        }
        return Shared;
    }

    auto Random32()
        -> Key32
    {
        Key32 Out{};
        if (RAND_bytes(Out.data(), static_cast<int>(Out.size())) != 1)
        {
            throw std::runtime_error("RAND_bytes failed");
        }
        return Out;
    }

    auto ComputePhoneAccountProof(const Digest& AccountSecret, const Digest& ClientFp,
        const Digest& ServerFp, const Key32& ServerNonce, const Key32& ClientNonce)
        -> Key32
    {
        return HmacSha256(AccountSecret, {AsBytes("LanRemote-PhoneHostAuth-v1"), ClientFp, ServerFp,
                                             ServerNonce, ClientNonce});
    }

    auto DeriveDirectionalKeys(const Key32& SharedSecret, const Key32& ServerNonce,
        const Key32& ClientNonce)
        -> std::pair<Key32, Key32>
    {
        std::array<std::uint8_t, 64> Salt{};
        std::memcpy(Salt.data(), ServerNonce.data(), 32);
        std::memcpy(Salt.data() + 32, ClientNonce.data(), 32);
        const auto Prk = HmacSha256(Salt, {SharedSecret});
        const std::uint8_t One = 1;
        const auto KeyC2S = HmacSha256(Prk, {AsBytes("LRPH-C2S-v1"), std::span<const std::uint8_t>(&One, 1)});
        const auto KeyS2C = HmacSha256(Prk, {AsBytes("LRPH-S2C-v1"), std::span<const std::uint8_t>(&One, 1)});
        return {KeyC2S, KeyS2C};
    }

    namespace
    {
        struct ThreadLocalCipherCtx
        {
            EVP_CIPHER_CTX* Ctx = nullptr;
            ThreadLocalCipherCtx() : Ctx(EVP_CIPHER_CTX_new()) {}
            ~ThreadLocalCipherCtx()
            {
                if (Ctx)
                {
                    EVP_CIPHER_CTX_free(Ctx);
                }
            }
        };

        auto GetThreadCipherCtx()
            -> EVP_CIPHER_CTX*
        {
            thread_local ThreadLocalCipherCtx Holder;
            if (!Holder.Ctx)
            {
                Holder.Ctx = EVP_CIPHER_CTX_new();
            }
            if (!Holder.Ctx)
            {
                throw std::runtime_error("AES-GCM cipher context failed");
            }
            EVP_CIPHER_CTX_reset(Holder.Ctx);
            return Holder.Ctx;
        }
    } // namespace

    auto EncryptGcmFrame(const Key32& Key, std::uint64_t Seq, std::uint8_t Type,
        std::span<const std::uint8_t> Payload)
        -> Bytes
    {
        const auto Nonce = BuildNonce(Seq);
        EVP_CIPHER_CTX* Ctx = GetThreadCipherCtx();
        Bytes Out(1 + Payload.size() + 16);
        int Len1 = 0;
        int Len2 = 0;
        int Len3 = 0;
        if (EVP_EncryptInit_ex(Ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
            EVP_CIPHER_CTX_ctrl(Ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(Nonce.size()), nullptr) != 1 ||
            EVP_EncryptInit_ex(Ctx, nullptr, nullptr, Key.data(), Nonce.data()) != 1 ||
            EVP_EncryptUpdate(Ctx, Out.data(), &Len1, &Type, 1) != 1)
        {
            throw std::runtime_error("AES-GCM encryption init failed");
        }
        if (!Payload.empty() &&
            EVP_EncryptUpdate(Ctx, Out.data() + Len1, &Len2, Payload.data(), static_cast<int>(Payload.size())) != 1)
        {
            throw std::runtime_error("AES-GCM encryption update failed");
        }
        if (EVP_EncryptFinal_ex(Ctx, Out.data() + Len1 + Len2, &Len3) != 1 ||
            EVP_CIPHER_CTX_ctrl(Ctx, EVP_CTRL_GCM_GET_TAG, 16, Out.data() + Len1 + Len2 + Len3) != 1)
        {
            throw std::runtime_error("AES-GCM encryption final failed");
        }
        Out.resize(static_cast<std::size_t>(Len1 + Len2 + Len3 + 16));
        return Out;
    }

    auto DecryptGcmFrameInto(const Key32& Key, std::uint64_t Seq, std::span<const std::uint8_t> Ciphertext,
        Bytes& OutPlain)
        -> std::uint8_t
    {
        if (Ciphertext.size() < 17)
        {
            throw std::runtime_error("Truncated AES-GCM frame");
        }
        const auto Nonce = BuildNonce(Seq);
        const std::size_t BodyLen = Ciphertext.size() - 16;
        EVP_CIPHER_CTX* Ctx = GetThreadCipherCtx();
        OutPlain.resize(BodyLen);
        int Len1 = 0;
        int Len2 = 0;
        if (EVP_DecryptInit_ex(Ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
            EVP_CIPHER_CTX_ctrl(Ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(Nonce.size()), nullptr) != 1 ||
            EVP_DecryptInit_ex(Ctx, nullptr, nullptr, Key.data(), Nonce.data()) != 1 ||
            EVP_DecryptUpdate(Ctx, OutPlain.data(), &Len1, Ciphertext.data(), static_cast<int>(BodyLen)) != 1 ||
            EVP_CIPHER_CTX_ctrl(Ctx, EVP_CTRL_GCM_SET_TAG, 16,
                const_cast<std::uint8_t*>(Ciphertext.data() + BodyLen)) != 1 ||
            EVP_DecryptFinal_ex(Ctx, OutPlain.data() + Len1, &Len2) != 1)
        {
            throw std::runtime_error("AES-GCM authentication failed");
        }
        const std::size_t Total = static_cast<std::size_t>(Len1 + Len2);
        if (Total < 1)
        {
            throw std::runtime_error("Empty decrypted frame");
        }
        OutPlain.resize(Total);
        return OutPlain[0];
    }
} // namespace lr::phone::detail
