#include "Accounts.hpp"

#include <openssl/crypto.h>
#include <array>
#include <algorithm>
#include <cstdint>
#include <stdexcept>
#ifdef HUB_SYSTEM_ARGON2
#include <argon2.h>
#else
#include <openssl/core_names.h>
#include <openssl/kdf.h>
#include <openssl/params.h>
#endif

namespace hub
{
    namespace
    {
        int Nibble(char C)
        {
            if (C >= '0' && C <= '9')
                return C - '0';
            if (C >= 'a' && C <= 'f')
                return C - 'a' + 10;
            return -1;
        }

        std::string Decode(std::string_view Value)
        {
            if (Value.size() % 2)
                return {};
            std::string Bytes(Value.size() / 2, '\0');
            for (std::size_t I = 0; I < Bytes.size(); ++I)
            {
                const int Hi = Nibble(Value[2 * I]), Lo = Nibble(Value[2 * I + 1]);
                if (Hi < 0 || Lo < 0)
                    return {};
                Bytes[I] = static_cast<char>((Hi << 4) | Lo);
            }
            return Bytes;
        }

        bool PrintableUtf8(std::string_view Bytes)
        {
            for (std::size_t I = 0; I < Bytes.size();)
            {
                auto Lead = static_cast<unsigned char>(Bytes[I++]);
                if (Lead < 0x80)
                {
                    if (Lead < 0x20 || Lead == 0x7f)
                        return false;
                    continue;
                }
                if (Lead < 0xc2 || Lead > 0xf4)
                    return false;
                unsigned Count = Lead < 0xe0 ? 1 : (Lead < 0xf0 ? 2 : 3);
                if (Count > Bytes.size() - I)
                    return false;
                unsigned Scalar = Lead & (0x7f >> (Count + 1));
                for (unsigned N = 0; N < Count; ++N)
                {
                    const auto Next = static_cast<unsigned char>(Bytes[I++]);
                    if ((Next & 0xc0) != 0x80)
                        return false;
                    Scalar = (Scalar << 6) | (Next & 0x3f);
                }
                if ((Count == 2 && Scalar < 0x800) || (Count == 3 && Scalar < 0x10000) ||
                    (Scalar >= 0xd800 && Scalar <= 0xdfff) || Scalar > 0x10ffff || Scalar < 0xa0)
                    return false;
            }
            return true;
        }
    } // namespace

    bool ValidName(std::string_view S)
    {
        const auto Alnum = [](char C) { return (C >= 'a' && C <= 'z') || (C >= '0' && C <= '9'); };
        return S.size() >= 3 && S.size() <= 64 && Alnum(S.front()) &&
            std::ranges::all_of(S, [&](char C) { return Alnum(C) || C == '.' || C == '_' || C == '-'; });
    }

    std::string EncodeHex(std::string_view S)
    {
        constexpr char Digits[] = "0123456789abcdef";
        std::string Result;
        Result.reserve(S.size() * 2);
        for (unsigned char C : S)
        {
            Result.push_back(Digits[C >> 4]);
            Result.push_back(Digits[C & 15]);
        }
        return Result;
    }

    std::string DecodeText(std::string_view Hex, std::size_t Minimum, std::size_t Maximum)
    {
        if (Hex.size() < Minimum * 2 || Hex.size() > Maximum * 2)
            return {};
        auto Value = Decode(Hex);
        return PrintableUtf8(Value) ? Value : std::string{};
    }

    std::string PasswordDigest(std::string Password, std::string SaltHex)
    {
        constexpr std::uint32_t Passes = 3, MemoryKiB = 65536, Lanes = 1;
        auto Salt = Decode(SaltHex);
        if (Salt.size() != 16)
            throw std::runtime_error("invalid account password salt");
        std::array<unsigned char, 32> Output{};
#ifdef HUB_SYSTEM_ARGON2
        const bool Ok = argon2id_hash_raw(Passes, MemoryKiB, Lanes, Password.data(), Password.size(),
                            Salt.data(), Salt.size(), Output.data(), Output.size()) == ARGON2_OK;
#else
        std::unique_ptr<EVP_KDF, decltype(&EVP_KDF_free)> Algorithm(
            EVP_KDF_fetch(nullptr, "ARGON2ID", nullptr), EVP_KDF_free);
        std::unique_ptr<EVP_KDF_CTX, decltype(&EVP_KDF_CTX_free)> Ctx(
            Algorithm ? EVP_KDF_CTX_new(Algorithm.get()) : nullptr, EVP_KDF_CTX_free);
        std::uint32_t Iter = Passes, Mem = MemoryKiB, Parallel = Lanes, Version = 0x13;
        OSSL_PARAM Params[]{
            OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_PASSWORD, Password.data(), Password.size()),
            OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, Salt.data(), Salt.size()),
            OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ITER, &Iter),
            OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_MEMCOST, &Mem),
            OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_LANES, &Parallel),
            OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_VERSION, &Version), OSSL_PARAM_construct_end()};
        const bool Ok = Ctx && EVP_KDF_derive(Ctx.get(), Output.data(), Output.size(), Params) == 1;
#endif
        OPENSSL_cleanse(Password.data(), Password.size());
        if (!Ok)
            throw std::runtime_error("Argon2id provider unavailable");
        return EncodeHex({reinterpret_cast<const char*>(Output.data()), Output.size()});
    }
} // namespace hub
