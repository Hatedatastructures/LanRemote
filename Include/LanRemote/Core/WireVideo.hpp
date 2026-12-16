#pragma once

/** @file
 * @brief 声明视频协商、采集源和显示控制的协议类型与编解码。
 */

#include <LanRemote/Core/Types.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace lr
{

    /** @brief 标识双方使用的视频编码。 */
    enum class VideoCodec
    {
        /** @brief 使用 H.264。 */
        H264,
        /** @brief 使用 AV1。 */
        Av1,
        /** @brief 使用 H.265 / HEVC（高压缩效率、原生 10-bit HDR 与 4:4:4 真彩支持）。 */
        Hevc
    };
    /** @brief 标识视频色度采样模式。 */
    enum class VideoChroma : std::uint8_t
    {
        /** @brief 标准 4:2:0 采样（低带宽、最广硬件兼容）。 */
        Yuv420 = 0,
        /** @brief 4:4:4 真彩无损色度采样（锐利彩色小字、设计稿与 UI 细节）。 */
        Yuv444 = 1
    };
    /** @brief 标识针对不同网络与负载环境的自适应调优档位。 */
    enum class StreamProfile : std::uint8_t
    {
        /** @brief 按链路与负载自动决策。 */
        Auto = 0,
        /** @brief 局域网极速低延迟档（最小缓冲、轻 FEC、零排队）。 */
        LanUltraLowLatency = 1,
        /** @brief 重载游戏高稳档（GPU 抢占、Spatial-AQ 清晰度保护、突发 FEC）。 */
        GamingHighLoad = 2,
        /** @brief 真彩文字清晰档（4:4:4 优先，拥塞时优先降帧保锐度）。 */
        TrueColorText = 3,
        /** @brief 公网均衡抗抖动档（延迟梯度防 Bufferbloat + 关键帧平滑 Pacing）。 */
        WanBalanced = 4,
        /** @brief 极端弱网抗丢包档（高比例 RS-FEC、防关键帧风暴与低码率保活）。 */
        WeakNetwork = 5
    };
    /** @brief 标识视频颜色模式。 */
    enum class VideoColor : std::uint8_t
    {
        /** @brief 使用标准动态范围。 */
        Sdr,
        /** @brief 使用 HDR10。 */
        Hdr10,
        /** @brief 由会话选择颜色模式。 */
        Automatic
    };
    /** @brief 标识媒体链路。 */
    enum class MediaRoute : std::uint8_t
    {
        /** @brief 直连局域网。 */
        Lan,
        /** @brief 直连公网。 */
        Internet,
        /** @brief 经 TURN UDP 转发。 */
        TurnUdp,
        /** @brief 经 TURN TLS 转发。 */
        TurnTls
    };

    /** @brief 保存视频协商所需的尺寸、码率及能力设置。 */
    struct VideoConfig
    {
        /** @brief 视频宽度上限，单位为像素。 */
        unsigned MaxWidth = 1920;
        /** @brief 视频高度上限，单位为像素。 */
        unsigned MaxHeight = 1080;
        /** @brief 视频帧率，单位为帧每秒。 */
        unsigned Fps = 60;
        /** @brief 视频码率，单位为千比特每秒。 */
        unsigned Kbps = 12000;
        /** @brief 接收抖动缓冲时长，单位为毫秒。 */
        unsigned JitterMs = 35;
        /** @brief 是否请求软件编码。 */
        bool Software = false;
        /** @brief 视频编码格式。 */
        VideoCodec Codec = VideoCodec::H264;
        /** @brief 网络预算，单位为千比特每秒。零表示未指定。 */
        unsigned NetworkKbps = 0;
        /** @brief 视频颜色模式。 */
        VideoColor Color = VideoColor::Sdr;
        /** @brief 是否请求虚拟显示器。 */
        bool VirtualDisplay = false;
        /** @brief 色度采样模式（默认 4:2:0，可选 4:4:4 真彩）。 */
        VideoChroma Chroma = VideoChroma::Yuv420;
        /** @brief 环境自适应调优档位。 */
        StreamProfile Profile = StreamProfile::Auto;
    };

    inline constexpr unsigned MaxVideoKbps = 50000;
    inline constexpr unsigned MaxNetworkKbps = 1000000;
    inline constexpr unsigned MaxRequestedVideoKbps = 1000000;
    inline constexpr VideoConfig AutomaticVideo{1920, 1080, 60, 12000, 35, false};
    inline constexpr VideoConfig HighBitrate{1920, 1080, 60, 45000, 35, false};
    inline constexpr VideoConfig Balanced{1280, 720, 30, 5000, 60, false};
    inline constexpr VideoConfig Compatible{1280, 720, 30, 4500, 60, true};
    inline constexpr unsigned Av1MaxKbps = 500000;
    inline constexpr unsigned HevcMaxKbps = 500000;
    inline constexpr std::array EightK{VideoConfig{7680, 4320, 30, 65000, 50, false, VideoCodec::Av1},
        VideoConfig{7680, 4320, 60, 110000, 50, false, VideoCodec::Av1},
        VideoConfig{7680, 4320, 120, 180000, 50, false, VideoCodec::Av1}};
    inline constexpr unsigned MaxSessionDisplays = 16;

    /** @brief 描述一个可选显示目标。 */
    struct DisplayMode
    {
        /** @brief 显示目标标识。 */
        unsigned Id = 0;
        /** @brief 宽度，单位为像素。 */
        unsigned Width = 0;
        /** @brief 高度，单位为像素。 */
        unsigned Height = 0;
        /** @brief 刷新率，单位为赫兹。 */
        unsigned Refresh = 0;
        /** @brief 是否为主显示器。 */
        bool Primary = false;
        /** @brief 显示目标是否启用 HDR。 */
        bool Hdr = false;
        /** @brief 是否为虚拟显示器。 */
        bool IsVirtual = false;
        bool operator==(const DisplayMode& Other) const = default;
    };
    /** @brief 虚拟显示请求的操作。 */
    enum class DisplayAction : std::uint8_t
    {
        /** @brief 列出当前显示器。 */
        List,
        /** @brief 创建虚拟显示器。 */
        Create,
        /** @brief 移除虚拟显示器。 */
        Remove
    };
    /** @brief 虚拟显示操作的线上结果。 */
    enum class DisplayStatus : std::uint8_t
    {
        /** @brief 操作可用。 */
        Available,
        /** @brief 权限不足。 */
        Denied,
        /** @brief 缺少驱动。 */
        DriverMissing,
        /** @brief 驱动拒绝此模式。 */
        ModeRejected,
        /** @brief 需先切换当前显示源。 */
        SwitchFirst,
        /** @brief 已有虚拟显示。 */
        AlreadyCreated,
        /** @brief 驱动繁忙。 */
        DriverBusy,
        /** @brief 驱动不兼容。 */
        DriverIncompatible,
        /** @brief 驱动暂不可用。 */
        DriverUnavailable
    };

    /** @brief 描述一次虚拟显示操作。 */
    struct DisplayCommand
    {
        /** @brief 请求的显示操作。 */
        DisplayAction Action = DisplayAction::List;
        /** @brief 宽度，单位为像素。 */
        unsigned Width = 0;
        /** @brief 高度，单位为像素。 */
        unsigned Height = 0;
        /** @brief 刷新率，单位为赫兹。 */
        unsigned Refresh = 0;
        /** @brief 可选目标显示标识（仅用于 Remove，0 表示移除最近创建的扩展虚拟屏）。 */
        unsigned TargetId = 0;
    };

    /** @brief 汇报虚拟显示操作结果和显示目标。 */
    struct DisplayInventory
    {
        /** @brief 显示操作结果。 */
        DisplayStatus Status = DisplayStatus::Denied;
        /** @brief 会话拥有的虚拟显示标识。零表示无。 */
        unsigned OwnedId = 0;
        /** @brief 可用的显示目标。 */
        std::vector<DisplayMode> Modes;
    };

    /** @brief 保存连接请求和对端期望的会话能力。 */
    struct ConnectRequest
    {
        /** @brief 请求的视频设置。 */
        VideoConfig Quality;
        /** @brief 会话恢复令牌。 */
        std::optional<Digest> Resume;
        /** @brief 请求的媒体链路。 */
        MediaRoute Route = MediaRoute::Lan;
        /** @brief 观看端是否支持 HDR。 */
        bool HdrSink = false;
        /** @brief 是否启用剪贴板。 */
        bool Clipboard = false;
        /** @brief 是否启用音频。 */
        bool Audio = false;
        /** @brief 是否请求对端的显示列表。 */
        bool ListDisplays = false;
        /** @brief 选中的显示标识。零使用默认目标。 */
        unsigned Display = 0;
        /** @brief 是否启用文件传输。 */
        bool Files = false;
        /** @brief 协商确认的色度采样模式（4:2:0 或 4:4:4 真彩）。 */
        VideoChroma Chroma = VideoChroma::Yuv420;
    };

    /** @brief 保存接受会话后双方使用的参数。 */
    struct Accepted
    {
        /** @brief 宽度，单位为像素。 */
        unsigned Width;
        /** @brief 高度，单位为像素。 */
        unsigned Height;
        /** @brief 视频帧率，单位为帧每秒。 */
        unsigned Fps;
        /** @brief 视频码率，单位为千比特每秒。 */
        unsigned Kbps;
        /** @brief 会话恢复令牌。 */
        Digest Resume;
        /** @brief 使用的编码器名称。 */
        std::string Encoder;
        /** @brief 编码器允许的最大码率，单位为千比特每秒。 */
        unsigned EncoderLimitKbps = 0;
        /** @brief 视频颜色模式。 */
        VideoColor Color = VideoColor::Sdr;
        /** @brief 是否已做色调映射。 */
        bool ToneMapped = false;
        /** @brief 是否启用剪贴板。 */
        bool Clipboard = false;
        /** @brief 是否启用音频。 */
        bool Audio = false;
        /** @brief 选中的显示标识。零使用默认目标。 */
        unsigned Display = 0;
        /** @brief 该会话可选的显示目标。 */
        std::vector<DisplayMode> Displays{};
        /** @brief 是否启用文件传输。 */
        bool Files = false;
        /** @brief 协商确认的色度采样模式（4:2:0 或 4:4:4 真彩）。 */
        VideoChroma Chroma = VideoChroma::Yuv420;
    };

    /** @brief 保存一次实时视频格式的尺寸、帧率和码率。 */
    struct VideoFormat
    {
        /** @brief 宽度，单位为像素。 */
        unsigned Width;
        /** @brief 高度，单位为像素。 */
        unsigned Height;
        /** @brief 视频帧率，单位为帧每秒。 */
        unsigned Fps;
        /** @brief 视频码率，单位为千比特每秒。 */
        unsigned Kbps;

        /** @brief 回退确认要求四个字段都与先前的格式相同。 */
        [[nodiscard]] constexpr auto operator==(const VideoFormat&) const noexcept
            -> bool = default;
    };

    /** @brief 描述采集源可提供的尺寸、刷新率和编码能力。 */
    struct SourceCapabilities
    {
        /** @brief 宽度，单位为像素。 */
        unsigned Width = 0, Height = 0, Refresh = 0;
        /** @brief 采集端是否支持 AV1。 */
        bool Av1 = false;
        /** @brief 采集端是否支持原生会话的高分辨率 H.264。 */
        bool NativeH264 = false;
    };

    /** @brief 保存显示模式的像素尺寸。 */
    struct ScreenSize
    {
        /** @brief 宽度，单位为像素。 */
        unsigned Width = 0;
        /** @brief 高度，单位为像素。 */
        unsigned Height = 0;
        bool operator==(const ScreenSize& Other) const = default;
    };

    /** @brief 保存显示器的原始和可选尺寸。 */
    struct ScreenModes
    {
        /** @brief 修改前的显示器尺寸。 */
        ScreenSize Original;
        /** @brief 可选尺寸列表。 */
        std::vector<ScreenSize> Sizes;
    };

    /** @brief 保存显示器的当前、推荐和可选缩放比例。 */
    struct ScreenScales
    {
        /** @brief 当前缩放百分比。 */
        unsigned Current = 0;
        /** @brief 推荐缩放百分比。 */
        unsigned Recommended = 0;
        /** @brief 可选缩放百分比。 */
        std::vector<unsigned> Values;
        bool operator==(const ScreenScales& Other) const = default;
    };

    /**
     * @brief 编码采集源能力。
     * @param Source 本端采集源能力。
     * @param NativeSession 是否启用原生会话扩展位。
     * @return 采集源能力的消息体。
     * @throws ProtocolError 字段不符合当前协议版本时抛出。
     */
    [[nodiscard]] auto MakeSourceCapabilities(const SourceCapabilities& Source, bool NativeSession = false)
        -> Bytes;

    /**
     * @brief 解码采集源能力。
     * @param Body 调用期间借用的完整消息体。
     * @param NativeSession 是否启用原生会话扩展位。
     * @return 采集源能力。
     * @throws ProtocolError 字段或载荷无效时抛出。
     */
    [[nodiscard]] auto ReadSourceCapabilities(std::span<const std::uint8_t> Body, bool NativeSession = false)
        -> SourceCapabilities;

    /**
     * @brief 编码显示目标标识。
     * @param Id 非零显示标识。
     * @return 显示目标标识的消息体。
     * @throws ProtocolError 字段不符合当前协议版本时抛出。
     */
    [[nodiscard]] auto MakeDisplayId(unsigned Id)
        -> Bytes;

    /**
     * @brief 解码显示目标标识。
     * @param Body 调用期间借用的完整消息体。
     * @return 显示目标标识。
     * @throws ProtocolError 字段或载荷无效时抛出。
     */
    [[nodiscard]] auto ReadDisplayId(std::span<const std::uint8_t> Body)
        -> unsigned;

    /**
     * @brief 编码显示尺寸。
     * @param Size 目标尺寸。
     * @return 显示尺寸的消息体。
     * @throws ProtocolError 字段不符合当前协议版本时抛出。
     */
    [[nodiscard]] auto MakeScreenSize(ScreenSize Size)
        -> Bytes;

    /**
     * @brief 解码显示尺寸。
     * @param Body 调用期间借用的完整消息体。
     * @return 显示尺寸。
     * @throws ProtocolError 字段或载荷无效时抛出。
     */
    [[nodiscard]] auto ReadScreenSize(std::span<const std::uint8_t> Body)
        -> ScreenSize;

    /**
     * @brief 编码显示尺寸列表。
     * @param Modes 原始和可选显示尺寸。
     * @return 显示尺寸列表的消息体。
     * @throws ProtocolError 字段不符合当前协议版本时抛出。
     */
    [[nodiscard]] auto MakeScreenModes(const ScreenModes& Modes)
        -> Bytes;

    /**
     * @brief 解码显示尺寸列表。
     * @param Body 调用期间借用的完整消息体。
     * @return 显示尺寸列表。
     * @throws ProtocolError 字段或载荷无效时抛出。
     */
    [[nodiscard]] auto ReadScreenModes(std::span<const std::uint8_t> Body)
        -> ScreenModes;

    /**
     * @brief 编码显示缩放列表。
     * @param Scales 当前、推荐和可选缩放。
     * @return 显示缩放列表的消息体。
     * @throws ProtocolError 字段不符合当前协议版本时抛出。
     */
    [[nodiscard]] auto MakeScreenScales(const ScreenScales& Scales)
        -> Bytes;

    /**
     * @brief 解码显示缩放列表。
     * @param Body 调用期间借用的完整消息体。
     * @return 显示缩放列表。
     * @throws ProtocolError 字段或载荷无效时抛出。
     */
    [[nodiscard]] auto ReadScreenScales(std::span<const std::uint8_t> Body)
        -> ScreenScales;

    /**
     * @brief 计算视频设置的编码与网络码率上限。
     * @param Video 当前配置。
     * @return 码率上限，单位为千比特每秒。
     */
    [[nodiscard]] auto VideoBitrateLimit(const VideoConfig& Video)
        -> unsigned;

    /**
     * @brief 把提交的视频码率限制到线上的可用范围。
     * @param Video 用户请求的配置。
     * @return 可用于编码协商请求的配置。
     * @throws ProtocolError 请求码率超过允许值时抛出。
     */
    auto VideoForWire(VideoConfig Video)
        -> VideoConfig;

    /**
     * @brief 编码基础连接请求。
     * @param Request 待发出的连接请求。
     * @return 基础连接请求的消息体。
     * @throws ProtocolError 字段不符合当前协议版本时抛出。
     */
    auto MakeConnect(const ConnectRequest& Request)
        -> Bytes;

    /**
     * @brief 解码基础连接请求。
     * @param Body 调用期间借用的完整消息体。
     * @param Codec 连接消息类型对应的编码器。
     * @return 基础连接请求。
     * @throws ProtocolError 字段或载荷无效时抛出。
     */
    auto ReadConnect(std::span<const std::uint8_t> Body, VideoCodec Codec = VideoCodec::H264)
        -> ConnectRequest;

    /**
     * @brief 编码基础连接应答。
     * @param Accepted 已选定的会话参数。
     * @param Codec 连接消息类型对应的编码器。
     * @return 基础连接应答的消息体。
     */
    [[nodiscard]] auto MakeAccepted(const Accepted& Accepted, VideoCodec Codec = VideoCodec::H264)
        -> Bytes;

    /**
     * @brief 解码基础连接应答。
     * @param Body 调用期间借用的完整消息体。
     * @param Codec 连接消息类型对应的编码器。
     * @return 基础连接应答。
     * @throws ProtocolError 字段或载荷无效时抛出。
     */
    [[nodiscard]] auto ReadAccepted(std::span<const std::uint8_t> Body, VideoCodec Codec = VideoCodec::H264)
        -> Accepted;

    /**
     * @brief 判断视频配置是否需要高级协商。
     * @param Video 待检查的配置。
     * @return 需要高级协商载荷时返回真。
     */
    [[nodiscard]] auto UsesAdvancedVideo(const VideoConfig& Video)
        -> bool;

    /**
     * @brief 编码高级连接请求。
     * @param Request 待发出的连接请求。
     * @param Workspace 是否使用带额外功能标志的工作区版本。
     * @return 高级连接请求的消息体。
     * @throws ProtocolError 字段不符合当前协议版本时抛出。
     * @throws ProtocolError 请求显示目标时需要工作区版本。
     */
    auto MakeAdvancedConnect(const ConnectRequest& Request, bool Workspace = false)
        -> Bytes;

    /**
     * @brief 解码高级连接请求。
     * @param Body 调用期间借用的完整消息体。
     * @param Workspace 是否使用带额外功能标志的工作区版本。
     * @return 高级连接请求。
     * @throws ProtocolError 字段或载荷无效时抛出。
     */
    auto ReadAdvancedConnect(std::span<const std::uint8_t> Body, bool Workspace = false)
        -> ConnectRequest;

    /**
     * @brief 编码高级连接应答。
     * @param Accepted 已选定的会话参数。
     * @param Codec 协商的编码器。
     * @param Workspace 是否使用带额外功能标志的工作区版本。
     * @return 高级连接应答的消息体。
     * @throws ProtocolError 字段不符合当前协议版本时抛出。
     */
    auto MakeAdvancedAccepted(const Accepted& Accepted, VideoCodec Codec, bool Workspace = false)
        -> Bytes;

    /**
     * @brief 解码高级连接应答。
     * @param Body 调用期间借用的完整消息体。
     * @param Codec 协商的编码器。
     * @param Workspace 是否使用带额外功能标志的工作区版本。
     * @return 高级连接应答。
     * @throws ProtocolError 字段或载荷无效时抛出。
     */
    [[nodiscard]] auto ReadAdvancedAccepted(
        std::span<const std::uint8_t> Body, VideoCodec Codec, bool Workspace = false)
        -> Accepted;

    /**
     * @brief 编码实时视频格式。
     * @param Format 待切换的视频格式。
     * @param Codec 当前会话的编码器。
     * @return 实时视频格式的消息体。
     * @throws ProtocolError 字段不符合当前协议版本时抛出。
     */
    [[nodiscard]] auto MakeVideoFormat(const VideoFormat& Format, VideoCodec Codec)
        -> Bytes;

    /**
     * @brief 解码实时视频格式。
     * @param Body 调用期间借用的完整消息体。
     * @param Codec 当前会话的编码器。
     * @return 实时视频格式。
     * @throws ProtocolError 字段或载荷无效时抛出。
     */
    [[nodiscard]] auto ReadVideoFormat(std::span<const std::uint8_t> Body, VideoCodec Codec)
        -> VideoFormat;

    /**
     * @brief 编码虚拟显示命令。
     * @param Command 待发出的显示操作。
     * @return 虚拟显示命令的消息体。
     * @throws ProtocolError 字段不符合当前协议版本时抛出。
     */
    [[nodiscard]] auto MakeDisplayCommand(const DisplayCommand& Command)
        -> Bytes;

    /**
     * @brief 解码虚拟显示命令。
     * @param Body 调用期间借用的完整消息体。
     * @return 虚拟显示命令。
     * @throws ProtocolError 字段或载荷无效时抛出。
     */
    [[nodiscard]] auto ReadDisplayCommand(std::span<const std::uint8_t> Body)
        -> DisplayCommand;

    /**
     * @brief 编码显示操作结果。
     * @param Inventory 操作状态和显示列表。
     * @return 显示操作结果的消息体。
     * @throws ProtocolError 字段不符合当前协议版本时抛出。
     */
    [[nodiscard]] auto MakeDisplayInventory(const DisplayInventory& Inventory)
        -> Bytes;

    /**
     * @brief 解码显示操作结果。
     * @param Body 调用期间借用的完整消息体。
     * @return 显示操作结果。
     * @throws ProtocolError 字段或载荷无效时抛出。
     */
    [[nodiscard]] auto ReadDisplayInventory(std::span<const std::uint8_t> Body)
        -> DisplayInventory;

    /**
     * @brief 计算本轮编码器码率目标。
     * @param Current 当前码率，单位为千比特每秒。
     * @param AvailableBps 可用带宽，单位为比特每秒。零表示未知。
     * @param EncoderLimitKbps 编码器码率上限，单位为千比特每秒。
     * @return 下一个码率目标。编码器上限不足时返回零。
     */
    [[nodiscard]] auto AdaptiveTargetKbps(unsigned Current, unsigned AvailableBps, unsigned EncoderLimitKbps)
        -> unsigned;
} // namespace lr
