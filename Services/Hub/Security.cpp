#include "Security.hpp"

#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>

#include <array>
#include <span>
#include <stdexcept>

namespace hub
{
    namespace
    {
        int NeedAlpn(SSL* Ssl, int* Alert, void*)
        {
            const unsigned char* Extension = nullptr;
            std::size_t Size = 0;
            if (SSL_client_hello_get0_ext(Ssl, TLSEXT_TYPE_application_layer_protocol_negotiation, &Extension,
                    &Size))
                return SSL_CLIENT_HELLO_SUCCESS;
            *Alert = SSL_AD_NO_APPLICATION_PROTOCOL;
            return SSL_CLIENT_HELLO_ERROR;
        }

        int VerifyCertificate(int Preverified, X509_STORE_CTX* Ctx)
        {
            // Device certificates are self-signed. The leaf DER fingerprint is authorized after proof of possession.
            if (X509_STORE_CTX_get_error_depth(Ctx) != 0)
                return Preverified;
            auto* Cert = X509_STORE_CTX_get_current_cert(Ctx);
            if (!Cert || X509_cmp_current_time(X509_get0_notBefore(Cert)) >= 0 ||
                X509_cmp_current_time(X509_get0_notAfter(Cert)) <= 0)
                return 0;
            if (Preverified)
                return 1;
            return X509_STORE_CTX_get_error(Ctx) == X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT &&
                X509_verify(Cert, X509_get0_pubkey(Cert)) == 1;
        }

        int ChooseAlpn(SSL* Ssl, const unsigned char** Out, unsigned char* OutLen, const unsigned char* Data,
            unsigned int Len, void* V2Enabled)
        {
            for (auto Selected : {HubV2TurnPortAlpn, HubV2Alpn, HubTurnPortAlpn, HubAlpn, TurnAlpn})
            {
                if ((Selected == HubV2Alpn || Selected == HubV2TurnPortAlpn) && !V2Enabled)
                    continue;
                for (unsigned int I = 0; I < Len;)
                {
                    const auto N = Data[I++];
                    if (!N || N > Len - I)
                        return SSL_TLSEXT_ERR_ALERT_FATAL;
                    if (std::string_view(reinterpret_cast<const char*>(Data + I), N) == Selected)
                    {
                        if (Selected != TurnAlpn)
                            SSL_set_verify(Ssl, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT,
                                VerifyCertificate);
                        else
                            SSL_set_verify(Ssl, SSL_VERIFY_NONE, nullptr);
                        *Out = Data + I;
                        *OutLen = N;
                        return SSL_TLSEXT_ERR_OK;
                    }
                    I += N;
                }
            }
            return SSL_TLSEXT_ERR_ALERT_FATAL;
        }

        std::string Hex(std::span<const unsigned char> Bytes)
        {
            constexpr char Digits[] = "0123456789abcdef";
            std::string Result;
            Result.reserve(Bytes.size() * 2);
            for (auto B : Bytes)
            {
                Result.push_back(Digits[B >> 4]);
                Result.push_back(Digits[B & 15]);
            }
            return Result;
        }
    } // namespace

    void ConfigureTls(boost::asio::ssl::context& Context, const Config& Config)
    {
        namespace asio = boost::asio;
        auto* Ctx = Context.native_handle();
        if (SSL_CTX_set_min_proto_version(Ctx, TLS1_2_VERSION) != 1 || SSL_CTX_set_num_tickets(Ctx, 0) != 1)
            throw std::runtime_error("cannot initialize TLS policy");
        SSL_CTX_set_options(Ctx, SSL_OP_NO_COMPRESSION | SSL_OP_NO_TICKET | SSL_OP_NO_RENEGOTIATION);
        SSL_CTX_set_session_cache_mode(Ctx, SSL_SESS_CACHE_OFF);
        SSL_CTX_set_max_cert_list(Ctx, 32 * 1024);
        SSL_CTX_set_verify_depth(Ctx, 4);
        SSL_CTX_set_client_hello_cb(Ctx, NeedAlpn, nullptr);
        SSL_CTX_set_alpn_select_cb(Ctx, ChooseAlpn, Config.AccountDb.empty() ? nullptr : Ctx);
        Context.set_password_callback(
            [](std::size_t, asio::ssl::context::password_purpose) { return std::string{}; });
        Context.use_certificate_chain(asio::buffer(ReadFile(Config.Certificate, 256 * 1024)));
        Context.use_private_key(asio::buffer(ReadFile(Config.Key, 64 * 1024)), asio::ssl::context::pem);
        if (SSL_CTX_check_private_key(Ctx) != 1)
            throw std::runtime_error("hub certificate and key do not match");
    }

    std::string_view NegotiatedAlpn(SSL* Ssl)
    {
        const unsigned char* Value = nullptr;
        unsigned int Len = 0;
        SSL_get0_alpn_selected(Ssl, &Value, &Len);
        return Len ? std::string_view(reinterpret_cast<const char*>(Value), Len) : std::string_view{};
    }

    std::string DeviceId(SSL* Ssl)
    {
        auto* Cert = SSL_get0_peer_certificate(Ssl);
        std::array<unsigned char, 32> Digest{};
        unsigned int Size = 0;
        if (!Cert || X509_digest(Cert, EVP_sha256(), Digest.data(), &Size) != 1 || Size != Digest.size())
            return {};
        return Hex(Digest);
    }

    std::string NewTicket()
    {
        std::array<unsigned char, 32> Random{};
        if (RAND_bytes(Random.data(), static_cast<int>(Random.size())) != 1)
            throw std::runtime_error("secure ticket generation failed");
        return Hex(Random);
    }

    std::string NewPairCode()
    {
        constexpr std::uint32_t Count = 100'000'000;
        constexpr auto Limit = ((std::uint64_t{1} << 32) / Count) * Count;
        std::uint32_t Random = 0;
        do
        {
            if (RAND_bytes(reinterpret_cast<unsigned char*>(&Random), sizeof(Random)) != 1)
                throw std::runtime_error("secure pairing code generation failed");
        }
        while (Random >= Limit);
        auto Code = std::to_string(Random % Count);
        Code.insert(0, 8 - Code.size(), '0');
        return Code;
    }

    std::string TurnCredentials(const Config& Config, std::string_view Device, std::chrono::seconds Ttl)
    {
        const auto Expiry = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch() + Ttl)
                                .count();
        const std::string Username = std::to_string(Expiry) + ":" + std::string(Device);
        std::array<unsigned char, EVP_MAX_MD_SIZE> Mac{};
        unsigned int Len = 0;
        if (!HMAC(EVP_sha1(), Config.TurnSecret.data(), static_cast<int>(Config.TurnSecret.size()),
                reinterpret_cast<const unsigned char*>(Username.data()), Username.size(), Mac.data(), &Len) ||
            Len != 20)
            throw std::runtime_error("TURN credential generation failed");
        std::array<unsigned char, 29> Password{};
        if (EVP_EncodeBlock(Password.data(), Mac.data(), static_cast<int>(Len)) != 28)
            throw std::runtime_error("TURN credential encoding failed");
        return "TURN " + Username + " " + reinterpret_cast<const char*>(Password.data());
    }
} // namespace hub
