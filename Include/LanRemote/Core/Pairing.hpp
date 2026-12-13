#pragma once

/** @file
 * @brief 声明设备寻址、配对码、配对窗口和信任记录。
 */

#include <LanRemote/Core/Types.hpp>

#include <chrono>
#include <compare>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lr
{

    inline constexpr std::uint16_t ControlPort = 45861;
    inline constexpr std::uint16_t PairingPort = 45862;
    inline constexpr std::uint16_t FirstMediaPort = 45900;
    inline constexpr std::uint16_t LastMediaPort = 45931;

    /** @brief 保存 IPv4 地址的网络序数值。 */
    struct IPv4
    {
        /** @brief 网络序 IPv4 数值，首字节在高位。 */
        std::uint32_t Value{};
        auto operator<=>(const IPv4& Other) const = default;

        /**
         * @brief 生成 IPv4 的点分十进制文本。
         * @return 含四个十进制八位组的地址。
         */
        [[nodiscard]] auto Str() const
            -> std::string;

        /**
         * @brief 判断 IPv4 地址是否属于私有或链路本地网段。
         * @return 命中允许的本地范围时返回真。
         */
        [[nodiscard]] auto IsLocalRange() const
            -> bool;

        /**
         * @brief 判断 IPv4 地址是否为可用的公网单播地址。
         * @return 地址通过公网范围检查时返回真。
         */
        [[nodiscard]] auto IsPublicUnicast() const
            -> bool;

        /**
         * @brief 检查两个 IPv4 地址是否共享指定长度的前缀。
         * @param Other 另一地址。
         * @param Bits 要比较的高位位数，应为 1 到 32。
         * @return 前缀相同且位数有效时返回真。
         */
        [[nodiscard]] auto SharesPrefix(IPv4 Other, unsigned Bits) const
            -> bool;

        /**
         * @brief 解析点分十进制地址。
         * @param Text 待解析的文本。
         * @return 成功时返回解析后的值，格式或字段无效时返回空值。
         */
        [[nodiscard]] static auto Parse(std::string_view Text)
            -> std::optional<IPv4>;
    };

    /** @brief 保存 IPv4 地址和端口。 */
    struct Address
    {
        /** @brief IPv4 地址。 */
        IPv4 Ip;
        /** @brief TCP 端口。 */
        std::uint16_t Port = ControlPort;
        auto operator<=>(const Address& Other) const = default;
    };

    /** @brief 保存连接设备所需的配对码字段。 */
    struct PairCode
    {
        /** @brief 设备控制地址。 */
        lr::Address Address;
        /** @brief 设备证书指纹。 */
        Digest Fingerprint;
        /** @brief 一次性配对令牌。 */
        Digest Token;
        /** @brief 连接所用中继的可选证书指纹。 */
        std::optional<Digest> HubCertificate{};

        /**
         * @brief 生成可复制的配对码。
         * @return 包含现有 LR1 或 LR2 格式的配对码。
         */
        [[nodiscard]] auto Str() const
            -> std::string;

        /**
         * @brief 解析 LR1 或 LR2 配对码。
         * @param Code 待解析的文本。
         * @return 成功时返回解析后的值，格式或字段无效时返回空值。
         */
        [[nodiscard]] static auto Parse(std::string_view Code)
            -> std::optional<PairCode>;
    };

    /** @brief 保存中继接入地址、证书指纹和邀请信息。 */
    struct RelayConnectionCode
    {
        /** @brief 中继接入地址。 */
        Address Service;
        /** @brief 中继证书指纹。 */
        Digest Certificate;
        /** @brief 中继可选邀请令牌。 */
        std::optional<Digest> Invitation;

        /**
         * @brief 解析 LRH1 或 LRH2 中继接入码。
         * @param Code 待解析的文本。
         * @return 成功时返回解析后的值，格式或字段无效时返回空值。
         */
        [[nodiscard]] static auto Parse(std::string_view Code)
            -> std::optional<RelayConnectionCode>;
    };

    /**
     * @brief 在配对令牌中写入可表示的到期秒数。
     * @param Random 调用方准备的随机字节。
     * @param Deadline 到期的系统时钟时间。
     * @return 带时间标记的令牌。时间超出 32 位无符号秒数时保留输入。
     */
    [[nodiscard]] auto DatedPairToken(Digest Random, std::chrono::sys_seconds Deadline)
        -> Digest;

    /**
     * @brief 读取令牌内嵌的过期时间。
     * @param Token 待检查的令牌字节。
     * @return 有日期标记时返回到期时间，否则返回空值。
     */
    [[nodiscard]] auto PairTokenDeadline(const Digest& Token)
        -> std::optional<std::chrono::sys_seconds>;

    /** @brief 管理有效期内可成功消费一次的配对令牌。 */
    class PairingWindow
    {
    public:
        /**
         * @brief 替换当前令牌并开启配对窗口。
         * @param NewToken 待匹配的令牌。
         * @param Deadline 窗口过期时刻；传入 `Clock::time_point::max()` 表示永久有效。
         * @param Reusable 为真时令牌在有效期内可重复使用，直至过期或显式关闭。
         */
        auto Open(Digest NewToken, Clock::time_point Deadline, bool Reusable = false)
            -> void;
        /** @brief 关闭配对窗口并丢弃令牌。 */
        auto Close()
            -> void;

        /**
         * @brief 查询是否可以消费配对令牌。
         * @param Now 当前单调时钟时间。
         * @return 存在尚未过期的令牌时返回真。
         */
        [[nodiscard]] auto Active(Clock::time_point Now) const
            -> bool;

        /**
         * @brief 查询当前配对窗口是否允许在有效期内重复使用。
         */
        [[nodiscard]] auto Reusable() const
            -> bool
        {
            return Reusable_;
        }

        /**
         * @brief 验证并消费配对令牌。
         * @param Candidate 对端提供的令牌。
         * @param Now 当前单调时钟时间。
         * @return 令牌匹配且未过期时返回真；非可复用窗口会同时关闭窗口。
         */
        auto Consume(const Digest& Candidate, Clock::time_point Now)
            -> bool;

    private:
        /** @brief 当前等待消费的令牌。 */
        std::optional<Digest> Token_;
        /** @brief 令牌过期的单调时钟时间。 */
        Clock::time_point Expiry_{};
        /** @brief 是否允许在有效期内重复使用同一配对令牌。 */
        bool Reusable_ = false;
    };

    /** @brief 保存受信任设备的持久化记录。 */
    struct Peer
    {
        /** @brief 设备证书指纹。 */
        Digest Fingerprint;
        /** @brief 设备显示名。 */
        std::string Name;
        /** @brief 设备控制地址。 */
        lr::Address Address;
        /** @brief 是否使用直连记录。 */
        bool Direct = false;
        /** @brief 连接所用中继的可选证书指纹。 */
        std::optional<Digest> HubCertificate{};
    };

    /**
     * @brief 把 32 字节编码成小写十六进制文本。
     * @param Value 待编码字节。
     * @return 64 字符的文本。
     */
    [[nodiscard]] auto Hex(const Digest& Value)
        -> std::string;

    /**
     * @brief 解析固定长度的十六进制文本。
     * @param Value 待解析文本。
     * @return 解码字节，长度或字符无效时返回空值。
     */
    [[nodiscard]] auto Unhex(std::string_view Value)
        -> std::optional<Digest>;

    /**
     * @brief 编码配对请求。
     * @param Name 本端设备名，编码时会清洗。
     * @param Token 配对令牌。
     * @return 配对请求的消息体。
     */
    [[nodiscard]] auto MakePairRequest(std::string_view Name, const Digest& Token)
        -> Bytes;

    /**
     * @brief 解码配对请求。
     * @param Body 调用期间借用的完整消息体。
     * @return 设备名和令牌。
     * @throws ProtocolError 名称或载荷无效时抛出。
     */
    auto ReadPairRequest(std::span<const std::uint8_t> Body)
        -> std::pair<std::string, Digest>;

    /**
     * @brief 编码配对成功应答。
     * @param Name 本端设备名，编码时会清洗。
     * @param Port 本端控制端口。
     * @return 配对应答的消息体。
     */
    [[nodiscard]] auto MakePaired(std::string_view Name, std::uint16_t Port)
        -> Bytes;

    /**
     * @brief 解码配对成功应答。
     * @param Body 调用期间借用的完整消息体。
     * @return 设备名和控制端口。
     * @throws ProtocolError 名称、端口或载荷无效时抛出。
     */
    [[nodiscard]] auto ReadPaired(std::span<const std::uint8_t> Body)
        -> std::pair<std::string, std::uint16_t>;

    /**
     * @brief 按已有版本编码信任记录。
     * @param Peers 调用期间借用的信任记录。
     * @return 可持久化的信任数据。含中继证书时使用第二版格式。
     * @throws ProtocolError 记录数超过上限时抛出。
     */
    [[nodiscard]] auto EncodePeers(std::span<const Peer> Peers)
        -> Bytes;

    /**
     * @brief 读取两个已发布版本的信任记录。
     * @param Storage 调用期间借用的完整信任数据。
     * @return 信任记录列表。
     * @throws ProtocolError 版本未知、记录重复或字段无效时抛出。
     */
    auto DecodePeers(std::span<const std::uint8_t> Storage)
        -> std::vector<Peer>;
} // namespace lr
