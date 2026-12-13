#pragma once

/** @file
 * @brief 管理已获本机批准的普通用户终端及断线保留期限。
 */
#include <LanRemote/Signaling/Control.hpp>

#include <filesystem>
#include <map>

namespace lr::terminal
{
    /** @brief 供主机本地用户与托管终端目录核对和结束的终端信息。 */
    struct TerminalInfo
    {
        std::uint64_t Id = 0;
        std::uint32_t Pid = 0;
        std::string Peer;
        bool Attached = false;
        std::string DirectoryLabel;
        std::string ShellName;
        std::uint64_t LastActivityEpochSec = 0;
        std::uint32_t SpectatorCount = 0;
        std::optional<int> LastExitCode;
        std::string TokenHex;
    };

    /** @brief 已校验的字符尺寸、续接资格和主机用户将核准的起始目录。 */
    struct OpenRequest
    {
        unsigned Columns = 80;
        unsigned Rows = 24;
        std::optional<Digest> Resume;
        std::filesystem::path Directory;
        std::string DirectoryLabel;
        bool ReadOnlySpectator = false;
        bool TakeoverWriter = false;
    };

    /** @brief 从终端输出流中解析 OSC 133 命令完成事件（免疫普通文本伪造）。 */
    [[nodiscard]] auto ParseOsc133ExitCode(std::span<const std::uint8_t> Chunk) -> std::optional<int>;

    /** @brief 序列化托管终端目录应答（UTF-8 TSV，供跨端接管与任务中心展示）。 */
    [[nodiscard]] auto EncodeTerminalInventory(const std::vector<TerminalInfo>& Items) -> Bytes;

    /** @brief 解码终端打开请求。路径语法验证期间不访问文件系统。 */
    [[nodiscard]] auto ReadOpenRequest(const Message& Frame) -> OpenRequest;

    /** @brief 只能由所属信令线程操作，最多保留三个会话。 */
    class TerminalHost
    {
    public:
        TerminalHost(std::function<void()> Changed, std::function<bool()> UserAvailable);
        /** @brief 返回当前可向本机用户展示的终端列表。 */
        [[nodiscard]] auto Inventory() const -> std::vector<TerminalInfo>;
        /** @brief 执行已批准的会话。标识仅对原证书有效，迟到的旧连接无法取得输入权。 */
        auto Run(std::shared_ptr<ControlChannel> Wire, Peer Owner, OpenRequest Request)
            -> asio::awaitable<void>;
        /** @brief 结束本机选定的会话。 */
        auto End(std::uint64_t Id) -> void;
        /** @brief 关闭设备相关的所有进程及活动连接。 */
        auto Revoke(const Digest& Peer) -> void;
        /** @brief 关闭所有会话，取消到期定时器。 */
        auto Clear() -> void;

    private:
        struct Entry;
        std::map<std::uint64_t, std::shared_ptr<Entry>> Entries_;
        std::function<void()> Changed_;
        std::function<bool()> UserAvailable_;
        std::uint64_t Sequence_ = 0;
    };
}
