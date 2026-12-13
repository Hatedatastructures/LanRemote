#pragma once

#include <LanRemote/Core/Protocol.hpp>

#include <functional>

struct x509_st;

namespace lr
{

    struct Identity
    {
        Digest Fingerprint{};
        std::string CertificatePem;
        std::string PrivateKeyPem;
        /** @brief 由机器身份持有方代签 TLS 摘要。 */
        std::function<Bytes(std::span<const std::uint8_t>)> SignTlsDigest;
    };

    Identity CreateIdentity(std::string_view DeviceName);
    Identity RestoreIdentity(std::string CertificatePem, std::string PrivateKeyPem);
    /** @brief 从只读证书和本机签名回调构造代理身份。 */
    Identity RestoreDelegatedIdentity(std::string CertificatePem,
        std::function<Bytes(std::span<const std::uint8_t>)> Sign);

    /** @brief 使用本机设备私钥签名当前 TLS 摘要。 */
    [[nodiscard]] auto SignIdentityDigest(const Identity& Device, std::span<const std::uint8_t> Hash)
        -> Bytes;
    Digest CertificateFingerprint(x509_st* Certificate);

} // namespace lr
