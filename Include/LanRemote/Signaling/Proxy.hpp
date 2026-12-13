#pragma once

#include <LanRemote/Core/Protocol.hpp>

namespace lr
{

    enum class ProxyType
    {
        None,
        HttpConnect,
        Socks5
    };

    struct ProxySettings
    {
        ProxyType Type = ProxyType::None;
        std::string Host;
        unsigned Port = 0;
        std::string User;
        std::string Password;
        bool operator==(const ProxySettings&) const = default;
    };

    std::string_view ProxyTypeName(ProxyType Type);
    ProxyType ParseProxyType(std::string_view Name);
    void ValidateProxy(const ProxySettings& Proxy);

    enum class ProxyFailure
    {
        None,
        Configuration,
        Resolve,
        Connect,
        Authentication,
        Denied,
        Protocol,
        Transport,
        Timeout,
        Cancelled
    };
    const char* ProxyFailureText(ProxyFailure Failure) noexcept;

    class ProxyError : public ProtocolError
    {
    public:
        explicit ProxyError(ProxyFailure Failure, unsigned ReplyCode = 0);

        [[nodiscard]] ProxyFailure Failure() const noexcept
        {
            return Reason;
        }

    private:
        ProxyFailure Reason;
    };

} // namespace lr
