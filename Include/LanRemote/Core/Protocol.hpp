#pragma once

/** @file
 * @brief 声明控制帧、会话阶段和剪贴板契约，并汇集消息相关入口。
 */

#include <LanRemote/Core/Pairing.hpp>
#include <LanRemote/Core/WireVideo.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lr
{

    inline constexpr std::size_t MaxClipboardBytes = 16 * 1024;
    /** @brief 剪贴板操作的线上结果。 */
    enum class ClipboardResult : std::uint8_t
    {
        /** @brief 成功。 */
        Success,
        /** @brief 操作被拒绝。 */
        Denied,
        /** @brief 剪贴板为空。 */
        Empty,
        /** @brief 内容超过限额。 */
        TooLarge,
        /** @brief 剪贴板不可用。 */
        Unavailable
    };

    inline constexpr std::size_t MaxMessage = 48 * 1024;
    inline constexpr std::size_t HeaderSize = 8;

    /** @brief 控制帧头中的消息类型，枚举顺序决定线上的编号。 */
    enum class Kind : std::uint8_t
    {
        /** @brief 发起配对。 */
        Pair = 1,
        /** @brief 发起控制连接。 */
        Connect,
        /** @brief 等待批准。 */
        Pending,
        /** @brief 拒绝请求。 */
        Reject,
        /** @brief 确认配对。 */
        Paired,
        /** @brief 接受基础会话。 */
        Accepted,
        /** @brief 发送 WebRTC 提议。 */
        Offer,
        /** @brief 发送 WebRTC 应答。 */
        Answer,
        /** @brief 发送 ICE 候选。 */
        Candidate,
        /** @brief 发送输入事件。 */
        Input,
        /** @brief 传递数据。 */
        Data,
        /** @brief 请求保活应答。 */
        Ping,
        /** @brief 确认保活。 */
        Pong,
        /** @brief 关闭当前连接。 */
        Close,
        /** @brief 请求重新协商。 */
        Restart,
        /** @brief 发起 AV1 连接。 */
        ConnectAv1,
        /** @brief 接受 AV1 会话。 */
        AcceptedAv1,
        /** @brief 发起高级连接。 */
        ConnectAdvanced,
        /** @brief 接受高级会话。 */
        AcceptedAdvanced,
        /** @brief 发起工作区连接。 */
        ConnectWorkspace,
        /** @brief 接受工作区会话。 */
        AcceptedWorkspace,
        /** @brief 请求读取剪贴板。 */
        ClipboardRead,
        /** @brief 请求写入剪贴板。 */
        ClipboardWrite,
        /** @brief 返回剪贴板操作结果。 */
        ClipboardReply,
        /** @brief 建立文件子连接。 */
        FileLink,
        /** @brief 请求传输信息。 */
        FilePoll,
        /** @brief 提出文件传输。 */
        FileOffer,
        /** @brief 回复文件传输请求。 */
        FileDecision,
        /** @brief 发送文件数据块。 */
        FileChunk,
        /** @brief 结束文件传输。 */
        FileDone,
        /** @brief 发起带名称的配对。 */
        PairNamed,
        /** @brief 请求切换视频格式。 */
        VideoFormat,
        /** @brief 回复格式切换结果。 */
        VideoFormatReply,
        /** @brief 探测视频格式。 */
        VideoProbe,
        /** @brief 返回视频探测结果。 */
        VideoProbeReply,
        /** @brief 请求操作虚拟显示。 */
        DisplayControl,
        /** @brief 返回虚拟显示操作结果。 */
        DisplayControlReply,
        /** @brief 切换会话视频源。 */
        VideoSwitch,
        /** @brief 请求采集源能力。 */
        SourceInfo,
        /** @brief 返回采集源能力。 */
        SourceInfoReply,
        /** @brief 操作虚拟显示并重启媒体。 */
        DisplayControlRestart,
        /** @brief 打开显示流。 */
        DisplayStreamOpen,
        /** @brief 关闭显示流。 */
        DisplayStreamClose,
        /** @brief 查询可选分辨率。 */
        ScreenModes,
        /** @brief 返回可选分辨率。 */
        ScreenModesReply,
        /** @brief 请求修改分辨率。 */
        ScreenModeSet,
        /** @brief 修改分辨率并重启媒体。 */
        ScreenModeRestart,
        /** @brief 查询显示缩放。 */
        ScreenScaleGet,
        /** @brief 请求修改显示缩放。 */
        ScreenScaleSet,
        /** @brief 返回显示缩放信息。 */
        ScreenScaleReply,
        /** @brief 查询已配对主机能单独打开的工作区工具。 */
        ToolCapabilities,
        /** @brief 一字节能力位，低两位依次表示独立文件和普通用户终端。 */
        ToolCapabilitiesReply,
        /** @brief 请求仅传输文件的会话，由主机本地批准。 */
        OpenFiles,
        /** @brief 请求创建或重新附着到本机批准的终端。 */
        OpenTerminal,
        /** @brief 返回终端进程和续接标识。 */
        TerminalReady,
        /** @brief 携带已收输出位置、视口与本次输入，按连接顺序处理。 */
        TerminalPoll,
        /** @brief 返回请求位置之后的终端输出。 */
        TerminalOutput,
        /** @brief 结束终端并回收其子进程。 */
        TerminalEnd,
        /** @brief 移动端在已认证局域网链路上请求使用系统分配的 UDP 端口接收 H.264。 */
        MobileDesktop,
        /** @brief 仅查看移动视频，主机在整个会话内拒绝键鼠输入。 */
        MobileView,
        /** @brief 按本机批准的用户目录创建项目终端。 */
        OpenProjectTerminal,
        /** @brief 请求已协商的远程安全注意序列。 */
        SendSas,
        /** @brief 在独立的已认证连接中请求逐次授权的工作区操作。 */
        ToolRequest,
        /** @brief 局域网直连时证明同账号身份的 HMAC 载荷。 */
        AccountLanAuth,
        /** @brief 主控轮询被控端富剪贴板最新摘要。 */
        ClipboardPoll,
        /** @brief 通告富剪贴板（文本、图片或文件清单）元数据。 */
        ClipboardMeta,
        /** @brief 回复富剪贴板传输确认或跳过。 */
        ClipboardAck,
        /** @brief 传输富剪贴板分片数据。 */
        ClipboardChunk,
        /** @brief 结束富剪贴板传输并原子写入本地剪贴板。 */
        ClipboardCommit,
        /** @brief 请求切换主机实体隐私遮罩与断线自动锁屏策略（O05）。 */
        PrivacyControl,
        /** @brief 返回主机隐私屏与锁屏策略实际生效状态（O05）。 */
        PrivacyReply,
        /** @brief 屏幕墙订阅方请求低带宽缩略图快照（W02）。 */
        PreviewSnapshotReq,
        /** @brief 主机返回带时间戳的低带宽缩略图 JPEG（W02）。 */
        PreviewSnapshotData,
        /** @brief 请求打开按项目授权的限时开发服务预览隧道（T08）。 */
        DevPreviewOpen,
        /** @brief 传输开发服务预览 HTTP/TCP 数据块（T08）。 */
        DevPreviewData,
        /** @brief 关闭或撤销开发服务预览隧道（T08）。 */
        DevPreviewClose,
        /** @brief 查询主机当前受托管终端会话清单（T04/T09）。 */
        TerminalList,
        /** @brief 返回主机受托管终端清单（T04/T09）。 */
        TerminalListReply,
        /** @brief 查询主机用户允许启动的游戏库清单（G05）。 */
        GameLibraryReq,
        /** @brief 返回主机授权游戏库清单（G05）。 */
        GameLibraryReply,
        /** @brief 携带已确认偏移量的断点续传文件请求（O02）。 */
        FileResumeOffer,
        /** @brief 查询受信任主机的硬件与系统规格信息。 */
        HostInfoReq,
        /** @brief 返回主机硬件与系统规格 JSON 载荷。 */
        HostInfoReply,
        /** @brief 移动端原生直连会话内动态切换采集显示器（2 字节大端 DisplayId）。 */
        SelectDisplay,
        /** @brief 被控端通告直连 UDP 输入快通道端口、128 位 SipHash 密钥与 STUN 公网端点（24 字节）。 */
        FastInputOffer,
        /** @brief 主控端回报本机 UDP 输入快通道端口与 STUN 公网端点（8 字节），触发协同打洞。 */
        FastInputReady,
        /** @brief 主控端提交主机独立安全密码挑战响应（HMAC-SHA256）。 */
        AccessAuth,
        /** @brief 被控端返回独立安全密码挑战（盐值+随机数）或校验/锁定结果。 */
        AccessAuthReply,
        /** @brief 主控/移动端上行 48kHz IMA-ADPCM 双向语音帧至被控端虚拟麦克风。 */
        VoiceUplink,
        /** @brief 副屏/并行桌面流动态调节前后台目标帧率（2B DisplayId + 2B TargetFps），实现零等待切屏秒唤醒。 */
        DisplayStreamRate,
        /** @brief 实时切换推流性能模式（1B 位掩码：bit0=帧率实时打满，bit1=码率实时打满；0=普通按需模式）。 */
        StreamPerfControl
    };
    /** @brief 连接请求的线上拒绝原因。 */
    enum class Rejection : std::uint8_t
    {
        /** @brief 对端未受信任。 */
        Untrusted = 1,
        /** @brief 凭据已过期。 */
        Expired,
        /** @brief 请求被拒绝。 */
        Declined,
        /** @brief 对端忙。 */
        Busy,
        /** @brief 对端不可用。 */
        Unavailable,
        /** @brief 协议不匹配。 */
        Protocol,
        /** @brief 显示不可用。 */
        Display,
        /** @brief 编码器不满足要求。 */
        Codec,
        /** @brief 虚拟显示不可用。 */
        VirtualDisplay,
        /** @brief HDR 不满足要求。 */
        Hdr,
        /** @brief 公网链路不可用。 */
        Internet,
        /** @brief 中继证书不符合预期。 */
        RelayCertificate,
        /** @brief 指定显示器不可用。 */
        Monitor
    };
    /** @brief 会话当前所处的阶段。 */
    enum class Phase
    {
        /** @brief 连接已断开。 */
        Disconnected,
        /** @brief 正在验证身份。 */
        Authenticating,
        /** @brief 正在等待确认。 */
        Confirmation,
        /** @brief 正在协商会话。 */
        Negotiating,
        /** @brief 正在传输媒体。 */
        Streaming,
        /** @brief 正在重新连接。 */
        Reconnecting
    };

    /** @brief 保存一个控制帧的类型和载荷。 */
    struct Message
    {
        /** @brief 控制帧类型。 */
        lr::Kind Kind;
        /** @brief 帧持有的载荷字节。 */
        Bytes Body;
    };

    /** @brief 增量解码控制帧并保留尚未完成的尾部。 */
    class FrameDecoder
    {
    public:
        /**
         * @brief 消耗一个输入分片并返回其中已完整收齐的控制帧。
         * @param Chunk 调用期间借用的字节，也可以包含多帧。
         * @return 已解码的有序控制帧。无完整帧时返回空列表。
         * @throws ProtocolError 分片过大或帧头无效时抛出。此前已消费的帧不会回退。
         */
        auto Feed(std::span<const std::uint8_t> Chunk)
            -> std::vector<Message>;

        /** @brief 清除当前尚未解码的输入字节。 */
        auto Reset()
            -> void
        {
            Storage_.clear();
        }

    private:
        /** @brief 尚未凑齐完整帧的输入字节。 */
        Bytes Storage_;
    };

    /**
     * @brief 编码完整控制帧。
     * @param Message 待编码的消息。
     * @return 帧头和载荷组成的字节。
     * @throws ProtocolError 消息体超过协议上限时抛出。
     */
    [[nodiscard]] auto Encode(const Message& Message)
        -> Bytes;

    /**
     * @brief 生成控制帧头。
     * @param Kind 消息类型值。
     * @param Size 消息体字节数。
     * @return 固定长度控制帧头。
     * @throws ProtocolError 消息体大小超出上限时抛出。
     */
    [[nodiscard]] auto EncodeHeader(Kind Kind, std::size_t Size)
        -> std::array<std::uint8_t, HeaderSize>;

    /**
     * @brief 验证控制帧头。
     * @param Header 调用期间借用的固定长度帧头。
     * @return 消息类型和消息体字节数。
     * @throws ProtocolError 协议版本、类型或长度无效时抛出。
     */
    auto DecodeHeader(std::span<const std::uint8_t, HeaderSize> Header)
        -> std::pair<Kind, std::size_t>;

    /**
     * @brief 校验剪贴板载荷长度、内部空字节和 UTF-8。
     * @param Text 调用期间借用的剪贴板字节。
     * @return 字节满足剪贴板协议限制时返回真。
     */
    [[nodiscard]] auto ValidClipboardText(std::span<const std::uint8_t> Text)
        -> bool;

    /**
     * @brief 检查新旧会话阶段是否允许直接切换。
     * @param From 当前阶段。
     * @param To 目标阶段。
     * @return 阶段相同、断开或允许切换时返回真。
     */
    [[nodiscard]] auto CanTransition(Phase From, Phase To)
        -> bool;

    /**
     * @brief 复制文本的原始字节。
     * @param Text 待复制的文本。
     * @return 拥有副本的字节数组。
     */
    [[nodiscard]] auto ToBytes(std::string_view Text)
        -> Bytes;

    /**
     * @brief 把字节原样复制到字符串。
     * @param Bytes 调用期间借用的内容。
     * @return 拥有副本的字符串。
     */
    [[nodiscard]] auto String(std::span<const std::uint8_t> Bytes)
        -> std::string;

    /**
     * @brief 清洗并截断设备名。
     * @param Name 原始设备名。
     * @return 协议允许使用的名称。没有有效显示内容时使用默认名。
     */
    [[nodiscard]] auto CleanName(std::string_view Name)
        -> std::string;

} // namespace lr
