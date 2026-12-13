#include <LanRemote/Signaling/Tls.hpp>

#include <openssl/ec.h>
#include <openssl/x509.h>

namespace lr
{
    namespace
    {
        using Signer = decltype(Identity::SignTlsDigest);

        auto SigningIndex() -> int
        {
            static const int Index = EC_KEY_get_ex_new_index(0, nullptr, nullptr,
                [](CRYPTO_EX_DATA*, const CRYPTO_EX_DATA*, void** Data, int, long, void*) -> int
                {
                    try
                    {
                        *Data = *Data ? new Signer(*static_cast<const Signer*>(*Data)) : nullptr;
                        return 1;
                    }
                    catch (const std::exception&)
                    {
                        return 0;
                    }
                },
                [](void*, void* Data, CRYPTO_EX_DATA*, int, long, void*)
                {
                    delete static_cast<Signer*>(Data);
                });
            return Index;
        }

        auto SigningMethod() -> const EC_KEY_METHOD*
        {
            static const std::unique_ptr<EC_KEY_METHOD, decltype(&EC_KEY_METHOD_free)> Method(
                []
                {
                    auto* Result = EC_KEY_METHOD_new(EC_KEY_OpenSSL());
                    if (Result)
                    {
                        EC_KEY_METHOD_set_sign(Result,
                            [](int, const unsigned char* Hash, int Size, unsigned char* Output,
                                unsigned int* Written, const BIGNUM*, const BIGNUM*, EC_KEY* Key)
                            {
                                const auto* Sign = static_cast<const Signer*>(EC_KEY_get_ex_data(Key, SigningIndex()));
                                try
                                {
                                    if (!Sign || Size != 32)
                                    {
                                        return 0;
                                    }
                                    const auto Signature = (*Sign)({Hash, static_cast<std::size_t>(Size)});
                                    if (Signature.empty() || Signature.size() > static_cast<unsigned>(ECDSA_size(Key)))
                                    {
                                        return 0;
                                    }
                                    std::copy(Signature.begin(), Signature.end(), Output);
                                    *Written = static_cast<unsigned int>(Signature.size());
                                    return 1;
                                }
                                catch (const std::exception&)
                                {
                                    return 0;
                                }
                            },
                            nullptr, nullptr);
                    }
                    return Result;
                }(),
                EC_KEY_METHOD_free);
            return Method.get();
        }

        auto UseDelegatedKey(SSL_CTX* Context, const Signer& Sign) -> void
        {
            const auto* Certificate = SSL_CTX_get0_certificate(Context);
            auto* PublicKey = Certificate ? X509_get0_pubkey(Certificate) : nullptr;
            const auto* PublicEc = PublicKey ? EVP_PKEY_get0_EC_KEY(PublicKey) : nullptr;
            const std::unique_ptr<EC_KEY, decltype(&EC_KEY_free)> Ec(
                PublicEc ? EC_KEY_dup(PublicEc) : nullptr, EC_KEY_free);
            const auto Index = SigningIndex();
            auto Bridge = std::make_unique<Signer>(Sign);
            if (!Ec || Index < 0 || !SigningMethod() || !EC_KEY_set_method(Ec.get(), SigningMethod()) ||
                !EC_KEY_set_ex_data(Ec.get(), Index, Bridge.get()))
            {
                throw std::runtime_error("could not attach the machine TLS signer");
            }
            (void)Bridge.release();
            const std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> Key(EVP_PKEY_new(), EVP_PKEY_free);
            if (!Key || EVP_PKEY_set1_EC_KEY(Key.get(), Ec.get()) != 1 ||
                SSL_CTX_use_PrivateKey(Context, Key.get()) != 1)
            {
                throw std::runtime_error("could not configure delegated device key");
            }
        }
    }

    bool VerifyDeviceCertificate(bool Preverified, asio::ssl::verify_context& Context)
    {
        auto* Store = Context.native_handle();
        const int Depth = X509_STORE_CTX_get_error_depth(Store);
        const int Failure = X509_STORE_CTX_get_error(Store);
        if (Depth != 0 || (!Preverified && Failure != X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT))
            return false;
        auto* Certificate = X509_STORE_CTX_get_current_cert(Store);
        if (!Certificate || X509_cmp_current_time(X509_get0_notBefore(Certificate)) >= 0 ||
            X509_cmp_current_time(X509_get0_notAfter(Certificate)) <= 0)
            return false;
        auto* Key = X509_get0_pubkey(Certificate);
        return Key && EVP_PKEY_is_a(Key, "EC") && EVP_PKEY_security_bits(Key) >= 128 &&
            X509_NAME_cmp(X509_get_subject_name(Certificate), X509_get_issuer_name(Certificate)) == 0 &&
            X509_verify(Certificate, Key) == 1;
    }

    TlsContext::TlsContext(const Identity& Identity, bool Server)
        : Context(Server ? asio::ssl::context::tls_server : asio::ssl::context::tls_client)
    {
        auto* SslContext = Context.native_handle();
        if (SSL_CTX_set_min_proto_version(SslContext, TLS1_3_VERSION) != 1)
        {
            throw std::runtime_error("could not require TLS 1.3");
        }
        SSL_CTX_set_options(SslContext, SSL_OP_NO_TICKET);
        SSL_CTX_set_session_cache_mode(SslContext, SSL_SESS_CACHE_OFF);
        SSL_CTX_set_max_cert_list(SslContext, 16 * 1024);
        if (Server)
        {
            SSL_CTX_set_alpn_select_cb(
                SslContext,
                [](SSL*, const unsigned char** Out, unsigned char* OutLength, const unsigned char* Data,
                    unsigned Length, void*)
                {
                    const unsigned char* Legacy = nullptr;
                    for (unsigned Index = 0; Index < Length;)
                    {
                        const auto Size = Data[Index++];
                        if (!Size || Size > Length - Index)
                            return SSL_TLSEXT_ERR_ALERT_FATAL;
                        const std::string_view Protocol(reinterpret_cast<const char*>(Data + Index), Size);
                        if (Protocol == NativeSessionAlpn)
                        {
                            *Out = Data + Index;
                            *OutLength = Size;
                            return SSL_TLSEXT_ERR_OK;
                        }
                        if (Protocol == SessionCapabilitiesAlpn)
                            Legacy = Data + Index;
                        Index += Size;
                    }
                    if (Legacy)
                    {
                        *Out = Legacy;
                        *OutLength = static_cast<unsigned char>(SessionCapabilitiesAlpn.size());
                        return SSL_TLSEXT_ERR_OK;
                    }
                    return SSL_TLSEXT_ERR_NOACK;
                },
                nullptr);
        }
        Context.use_certificate(asio::buffer(Identity.CertificatePem), asio::ssl::context::pem);
        if (Identity.SignTlsDigest)
        {
            UseDelegatedKey(SslContext, Identity.SignTlsDigest);
        }
        else
        {
            Context.use_private_key(asio::buffer(Identity.PrivateKeyPem), asio::ssl::context::pem);
        }
        if (SSL_CTX_check_private_key(SslContext) != 1)
            throw std::runtime_error("device identity key mismatch");
        Context.set_verify_mode(asio::ssl::verify_peer | asio::ssl::verify_fail_if_no_peer_cert);
    }

} // namespace lr
