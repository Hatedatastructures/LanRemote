#include <LanRemote/Signaling/Identity.hpp>

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <limits>
#include <memory>

namespace lr
{
    namespace
    {

        class OpenSslPtr
        {
        public:
            OpenSslPtr(EVP_PKEY* Value) : Pkey(Value)
            {
            }

            ~OpenSslPtr()
            {
                EVP_PKEY_free(Pkey);
            }

            EVP_PKEY* Get() const
            {
                return Pkey;
            }

        private:
            EVP_PKEY* Pkey;
        };

        class X509Ptr
        {
        public:
            X509Ptr(X509* Value) : Value(Value)
            {
            }

            ~X509Ptr()
            {
                X509_free(Value);
            }

            X509* Get() const
            {
                return Value;
            }

        private:
            X509* Value;
        };

        class BioPtr
        {
        public:
            BioPtr(BIO* Value) : Value(Value)
            {
            }

            ~BioPtr()
            {
                BIO_free(Value);
            }

            BIO* Get() const
            {
                return Value;
            }

        private:
            BIO* Value;
        };

        void FailIf(bool Failed, const char* Message)
        {
            if (Failed)
                throw std::runtime_error(Message);
        }

        std::string BioString(BIO* Bio)
        {
            char* Data = nullptr;
            const auto Size = BIO_get_mem_data(Bio, &Data);
            return {Data, Data + Size};
        }

    } // namespace

    Identity CreateIdentity(std::string_view DeviceName)
    {
        const auto Name = CleanName(DeviceName);
        std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> Context(
            EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr), EVP_PKEY_CTX_free);
        FailIf(!Context || EVP_PKEY_keygen_init(Context.get()) <= 0 ||
                EVP_PKEY_CTX_set_ec_paramgen_curve_nid(Context.get(), NID_X9_62_prime256v1) <= 0,
            "EC key setup failed");
        EVP_PKEY* RawKey = nullptr;
        const auto Generated = EVP_PKEY_keygen(Context.get(), &RawKey);
        OpenSslPtr Key(RawKey);
        FailIf(Generated <= 0 || !Key.Get(), "EC key generation failed");

        X509Ptr Certificate(X509_new());
        FailIf(!Certificate.Get(), "X509 allocation failed");
        // A peer's clock can lag when it receives a newly issued device identity.
        constexpr long ClockSkewSeconds = 60;
        FailIf(ASN1_INTEGER_set(X509_get_serialNumber(Certificate.Get()), 1) != 1 ||
                X509_gmtime_adj(X509_getm_notBefore(Certificate.Get()), -ClockSkewSeconds) == nullptr ||
                X509_gmtime_adj(X509_getm_notAfter(Certificate.Get()), 60L * 60L * 24L * 3650L) == nullptr ||
                X509_set_pubkey(Certificate.Get(), Key.Get()) != 1,
            "X509 setup failed");
        X509_NAME* Subject = X509_get_subject_name(Certificate.Get());
        FailIf(!Subject ||
                X509_NAME_add_entry_by_txt(Subject, "CN", MBSTRING_UTF8,
                    reinterpret_cast<const unsigned char*>(Name.data()), static_cast<int>(Name.size()), -1,
                    0) != 1 ||
                X509_set_issuer_name(Certificate.Get(), Subject) != 1 ||
                X509_sign(Certificate.Get(), Key.Get(), EVP_sha256()) <= 0,
            "X509 signing failed");

        BioPtr CertificateBio(BIO_new(BIO_s_mem()));
        BioPtr KeyBio(BIO_new(BIO_s_mem()));
        FailIf(!CertificateBio.Get() || !KeyBio.Get() ||
                PEM_write_bio_X509(CertificateBio.Get(), Certificate.Get()) != 1 ||
                PEM_write_bio_PrivateKey(KeyBio.Get(), Key.Get(), nullptr, nullptr, 0, nullptr, nullptr) != 1,
            "PEM encoding failed");
        return {CertificateFingerprint(Certificate.Get()), BioString(CertificateBio.Get()),
            BioString(KeyBio.Get()), {}};
    }

    Identity RestoreIdentity(std::string CertificatePem, std::string PrivateKeyPem)
    {
        constexpr auto MaxLength = static_cast<std::size_t>(std::numeric_limits<int>::max());
        FailIf(CertificatePem.empty() || PrivateKeyPem.empty() || CertificatePem.size() > MaxLength ||
                PrivateKeyPem.size() > MaxLength,
            "invalid identity PEM length");
        BioPtr CertificateBio(
            BIO_new_mem_buf(CertificatePem.data(), static_cast<int>(CertificatePem.size())));
        BioPtr KeyBio(BIO_new_mem_buf(PrivateKeyPem.data(), static_cast<int>(PrivateKeyPem.size())));
        FailIf(!CertificateBio.Get() || !KeyBio.Get(), "identity PEM allocation failed");
        X509Ptr Certificate(PEM_read_bio_X509(CertificateBio.Get(), nullptr, nullptr, nullptr));
        FailIf(!Certificate.Get(), "invalid stored certificate");
        OpenSslPtr Key(PEM_read_bio_PrivateKey(KeyBio.Get(), nullptr, nullptr, nullptr));
        FailIf(!Key.Get() || X509_check_private_key(Certificate.Get(), Key.Get()) != 1,
            "stored certificate and private key do not match");
        return {CertificateFingerprint(Certificate.Get()), std::move(CertificatePem),
            std::move(PrivateKeyPem), {}};
    }

    Identity RestoreDelegatedIdentity(std::string CertificatePem,
        std::function<Bytes(std::span<const std::uint8_t>)> Sign)
    {
        FailIf(!Sign || CertificatePem.empty() || CertificatePem.size() > 16 * 1024,
            "invalid delegated identity");
        BioPtr CertificateBio(BIO_new_mem_buf(CertificatePem.data(), static_cast<int>(CertificatePem.size())));
        FailIf(!CertificateBio.Get(), "identity PEM allocation failed");
        X509Ptr Certificate(PEM_read_bio_X509(CertificateBio.Get(), nullptr, nullptr, nullptr));
        FailIf(!Certificate.Get() || !EVP_PKEY_is_a(X509_get0_pubkey(Certificate.Get()), "EC"),
            "invalid delegated certificate");
        return {CertificateFingerprint(Certificate.Get()), std::move(CertificatePem), {}, std::move(Sign)};
    }

    auto SignIdentityDigest(const Identity& Device, std::span<const std::uint8_t> Hash) -> Bytes
    {
        FailIf(Hash.size() != 32 || Device.PrivateKeyPem.empty(), "invalid TLS signature request");
        BioPtr KeyBio(BIO_new_mem_buf(Device.PrivateKeyPem.data(), static_cast<int>(Device.PrivateKeyPem.size())));
        FailIf(!KeyBio.Get(), "identity key allocation failed");
        OpenSslPtr Key(PEM_read_bio_PrivateKey(KeyBio.Get(), nullptr, nullptr, nullptr));
        FailIf(!Key.Get() || !EVP_PKEY_is_a(Key.Get(), "EC"), "invalid TLS signing key");
        const std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> Context(
            EVP_PKEY_CTX_new(Key.Get(), nullptr), EVP_PKEY_CTX_free);
        std::size_t Size = 0;
        FailIf(!Context || EVP_PKEY_sign_init(Context.get()) <= 0 ||
            EVP_PKEY_CTX_set_signature_md(Context.get(), EVP_sha256()) <= 0 ||
            EVP_PKEY_sign(Context.get(), nullptr, &Size, Hash.data(), Hash.size()) <= 0 || Size > 128,
            "TLS signature setup failed");
        Bytes Signature(Size);
        FailIf(EVP_PKEY_sign(Context.get(), Signature.data(), &Size, Hash.data(), Hash.size()) <= 0,
            "TLS signature failed");
        Signature.resize(Size);
        return Signature;
    }

    Digest CertificateFingerprint(X509* Certificate)
    {
        Digest Fingerprint{};
        unsigned int Size = 0;
        if (!Certificate || X509_digest(Certificate, EVP_sha256(), Fingerprint.data(), &Size) != 1 ||
            Size != Fingerprint.size())
            throw ProtocolError("missing or invalid peer certificate");
        return Fingerprint;
    }

} // namespace lr
