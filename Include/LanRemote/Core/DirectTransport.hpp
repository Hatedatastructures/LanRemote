#pragma once

/** @file
 * @brief 声明零 GStreamer 局域网直连引擎的视频分片、RS-FEC 组帧、累计相对输入与硬件光标协议。
 */

#include <LanRemote/Core/Fec.hpp>
#include <LanRemote/Core/Input.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace lr
{
    /** @brief 直连极速 UDP 数据包类型。 */
    enum class DirectPacketKind : std::uint8_t
    {
        /** @brief 带 RS-FEC 保护的视频帧分片。 */
        VideoShard = 1,
        /** @brief 累计相对位移与状态的高频输入包（丢包零重传自恢复）。 */
        InputFast = 2,
        /** @brief 可靠语义的离散输入包（按键、点击、滚轮、释放）。 */
        InputEvent = 3,
        /** @brief 主机端提取的硬件光标形状与热点同步。 */
        CursorShape = 4,
        /** @brief 接收端按需请求立即插入 IDR 关键帧。 */
        KeyframeRequest = 5,
        /** @brief 亚毫秒 RTT 探测请求。 */
        Ping = 6,
        /** @brief 亚毫秒 RTT 探测响应。 */
        Pong = 7,
        /** @brief 接收端 BBR 拥塞/丢帧遥测反馈（用于零缓冲膨胀动态码率与微步调发送）。 */
        Feedback = 8,
        /** @brief 接收端选择性缺片 NACK 请求（丢包超出 RS-FEC 冗余时 <3ms 补发缺失分片）。 */
        Nack = 9
    };

    /** @brief 单帧选择性 NACK 请求（帧号 + 缺失数据分片 64 位位图）。 */
    struct DirectNackRequest
    {
        std::uint32_t FrameId = 0;
        std::uint64_t MissingMask = 0;
    };

    /** @brief 18 字节固定头部的直连视频分片元信息。 */
    struct DirectShardHeader
    {
        /** @brief 数据包类型。 */
        DirectPacketKind Kind = DirectPacketKind::VideoShard;
        /** @brief 单调递增的视频帧编号。 */
        std::uint32_t FrameId = 0;
        /** @brief 当前分片在组内的序号（0..DataShards+ParityShards-1）。 */
        std::uint8_t ShardIndex = 0;
        /** @brief 本帧数据分片数量。 */
        std::uint8_t DataShards = 0;
        /** @brief 本帧冗余校验分片数量。 */
        std::uint8_t ParityShards = 0;
        /** @brief 标志位（bit 0 = 关键帧）。 */
        std::uint8_t Flags = 0;
        /** @brief 完整帧原始载荷字节数（写入在帧头中便于精准去填充）。 */
        std::uint32_t FrameBytes = 0;
        /** @brief 发送端微秒级时间戳低 32 位，用于单向抖动与 RTT 测量。 */
        std::uint32_t TimestampUs = 0;
    };

    /** @brief 直连分片头部编码后的固定字节数。 */
    inline constexpr std::size_t DirectShardHeaderSize = 18;
    /** @brief 公网安全 MTU 载荷上限（1180 B，兼容 PPPoE/VPN/IPv6 隧道）。 */
    inline constexpr std::size_t DirectMaxShardPayload = 1180;
    /** @brief 局域网以太网 1500 MTU 极致吞吐载荷上限（减少 ~19% 发包与中断次数）。 */
    inline constexpr std::size_t DirectLanShardPayload = 1400;
    /** @brief 关键帧标志位。 */
    inline constexpr std::uint8_t DirectFlagKeyframe = 0x01u;
    /** @brief 子帧切片流水线标志位（启用后 Flags bit 4..5 为 SliceIndex，bit 6..7 为 SliceCount-1）。 */
    inline constexpr std::uint8_t DirectFlagSliced = 0x02u;

    /** @brief 打包 4K240 子帧切片标志位（支持 1..4 水平切片并行编解码传输）。 */
    [[nodiscard]] constexpr auto PackSliceFlags(bool Keyframe, std::uint8_t SliceIndex,
        std::uint8_t SliceCount) noexcept
        -> std::uint8_t
    {
        const std::uint8_t Base = Keyframe ? DirectFlagKeyframe : 0u;
        if (SliceCount <= 1 || SliceCount > 4 || SliceIndex >= SliceCount)
        {
            return Base;
        }
        return static_cast<std::uint8_t>(
            Base | DirectFlagSliced | ((SliceIndex & 0x03u) << 4) | (((SliceCount - 1u) & 0x03u) << 6));
    }

    /** @brief 从 Flags 中提取子帧切片序号（0..3）。 */
    [[nodiscard]] constexpr auto UnpackSliceIndex(std::uint8_t Flags) noexcept
        -> std::uint8_t
    {
        return (Flags & DirectFlagSliced) ? static_cast<std::uint8_t>((Flags >> 4) & 0x03u) : 0u;
    }

    /** @brief 从 Flags 中提取子帧总切片数（1..4）。 */
    [[nodiscard]] constexpr auto UnpackSliceCount(std::uint8_t Flags) noexcept
        -> std::uint8_t
    {
        return (Flags & DirectFlagSliced) ? static_cast<std::uint8_t>(((Flags >> 6) & 0x03u) + 1u) : 1u;
    }

    /**
     * @brief 计算超高速 64 位带密钥 SipHash-1-3 认证标签（每分片 ~40ns），在接触重组器前拦截伪造/损坏分片。
     * @param Key0 128 位认证密钥低 64 位。
     * @param Key1 128 位认证密钥高 64 位。
     * @param Data 待认证字节切片。
     * @return 64 位认证 MAC。
     */
    [[nodiscard]] auto SipHash13(std::uint64_t Key0, std::uint64_t Key1,
        std::span<const std::uint8_t> Data) noexcept
        -> std::uint64_t;

    /** @brief 编码直连视频分片头部。 */
    [[nodiscard]] auto EncodeDirectShardHeader(const DirectShardHeader& Header)
        -> std::array<std::uint8_t, DirectShardHeaderSize>;

    /** @brief 解码直连视频分片头部，魔数或字段越界时返回空值。 */
    [[nodiscard]] auto DecodeDirectShardHeader(std::span<const std::uint8_t> Bytes)
        -> std::optional<DirectShardHeader>;

    /** @brief 完整重组后的视频帧或子帧切片。 */
    struct AssembledVideoFrame
    {
        /** @brief 帧编号（在子帧切片模式下可为 FrameId*4 + SliceIndex 唯一标识）。 */
        std::uint32_t FrameId = 0;
        /** @brief 是否为关键帧。 */
        bool Keyframe = false;
        /** @brief 子帧切片序号（0..SliceCount-1）。 */
        std::uint8_t SliceIndex = 0;
        /** @brief 本帧总切片数（1 表示整帧，4 表示 4K240 四切片流水线）。 */
        std::uint8_t SliceCount = 1;
        /** @brief 发送端时间戳（微秒）。 */
        std::uint32_t TimestampUs = 0;
        /** @brief 是否经过 RS-FEC 纠错恢复。 */
        bool RecoveredByFec = false;
        /** @brief 完整编码载荷。 */
        std::vector<std::uint8_t> Payload;
    };

    /** @brief 零分配连续内存分片器：复用单块连续 Arena 缓冲，热路径单帧 0 次堆分配。 */
    class DirectFragmenter
    {
    public:
        /**
         * @brief 将完整编码帧切分并计算 AVX2 RS-FEC 冗余分片，全部写入内部连续 Arena。
         * @param FrameId 单调递增帧号。
         * @param Payload 完整编码帧字节。
         * @param Keyframe 是否为关键帧。
         * @param TimestampUs 发送时间戳（微秒）。
         * @param FecPercent 冗余百分比。
         * @param MaxShardPayload 单片目标上限。超过 64 个数据片时改为均分成 64 片。
         * @param ExtraFlags 附加的切片标志。
         * @return 成功生成的总分片数（数据 + 冗余）；输入无效时返回 0。
         */
        [[nodiscard]] auto Fragment(std::uint32_t FrameId, std::span<const std::uint8_t> Payload,
            bool Keyframe, std::uint32_t TimestampUs, unsigned FecPercent = 20,
            std::size_t MaxShardPayload = DirectMaxShardPayload, std::uint8_t ExtraFlags = 0)
            -> std::size_t;

        /** @brief 返回最近一次分片生成的总包数。 */
        [[nodiscard]] auto PacketCount() const noexcept
            -> std::size_t
        {
            return PacketCount_;
        }

        /** @brief 返回最近一次分片中每个完整数据包（含 18 字节头部）的字节数。 */
        [[nodiscard]] auto PacketSize() const noexcept
            -> std::size_t
        {
            return PacketSize_;
        }

        /** @brief 返回第 Index 个完整数据包的只读视图（仅在下一次 Fragment 调用前有效）。 */
        [[nodiscard]] auto PacketAt(std::size_t Index) const noexcept
            -> std::span<const std::uint8_t>
        {
            return std::span<const std::uint8_t>(Slab_.data() + Index * Stride_, PacketSize_);
        }

        /** @brief 返回当前内部 Arena 占用的堆内存字节数。 */
        [[nodiscard]] auto MemoryBytes() const noexcept
            -> std::size_t
        {
            return Slab_.capacity();
        }

        /** @brief 若内部缓冲因偶发大关键帧膨胀超过上限，立即收缩至低内存水位。 */
        auto ShrinkIfOversized(std::size_t MaxRetainedBytes = 128 * 1024)
            -> void;

    private:
        std::vector<std::uint8_t> Slab_;
        std::size_t PacketCount_ = 0;
        std::size_t PacketSize_ = 0;
        std::size_t Stride_ = 0;
    };

    /**
     * @brief 将完整编码帧切分为等长分片并附加自适应 Reed-Solomon 冗余分片。
     * @param FrameId 单调递增帧号。
     * @param Payload 完整编码帧字节。
     * @param Keyframe 是否为关键帧（关键帧自动提升冗余比例）。
     * @param TimestampUs 发送时间戳（微秒）。
     * @param FecPercent 冗余百分比，例如 20 表示约 20% 校验分片（至少 1 片）。
     * @param MaxShardPayload 单片最大字节数。
     * @return 所有可直接加密并发送的完整分片包列表。
     */
    [[nodiscard]] auto FragmentVideoFrame(std::uint32_t FrameId, std::span<const std::uint8_t> Payload,
        bool Keyframe, std::uint32_t TimestampUs, unsigned FecPercent = 20,
        std::size_t MaxShardPayload = DirectMaxShardPayload)
        -> std::vector<std::vector<std::uint8_t>>;

    /** @brief 视频分片重组器。凑齐任意 DataShards 立即纠错交付并丢弃过期旧帧。 */
    class DirectVideoReassembler
    {
    public:
        /**
         * @brief 投递一个到达的视频分片包。
         * @param Packet 含 18 字节头部与分片载荷的完整数据包。
         * @return 本次恰好集齐完整帧时立即返回；否则返回空值。
         */
        [[nodiscard]] auto PushShard(std::span<const std::uint8_t> Packet)
            -> std::optional<AssembledVideoFrame>;

        /**
         * @brief 投递分片。集齐时优先交换数据缓冲，未集齐时保持 Output 不变。
         * @param Packet 含 18 字节头部与分片载荷的完整数据包。
         * @param Output 可复用的帧输出对象，成功后其旧存储可能移交给重组槽位。
         * @param ArrivalUs 单调时钟微秒数，首片为零时不生成补发请求。
         * @return 本次恰好集齐完整帧时返回真。
         */
        [[nodiscard]] auto PushShardInto(std::span<const std::uint8_t> Packet, AssembledVideoFrame& Output,
            std::uint64_t ArrivalUs = 0)
            -> bool;

        /** @brief 收集超时未集齐分片的活跃槽位 NACK 位图，每槽仅触发一次选择性补发。 */
        auto CollectNackRequests(std::uint64_t NowUs, std::uint64_t MinAgeUs,
            std::vector<DirectNackRequest>& Out)
            -> void;

        /** @brief 返回因无法凑齐而被新帧淘汰的丢帧总数。 */
        [[nodiscard]] auto DroppedFrames() const noexcept
            -> std::uint64_t
        {
            return DroppedFrames_;
        }

        /** @brief 返回经 RS-FEC 零重传成功救回的帧数。 */
        [[nodiscard]] auto RecoveredFrames() const noexcept
            -> std::uint64_t
        {
            return RecoveredFrames_;
        }

        /** @brief 清空内部重组窗口。 */
        auto Reset()
            -> void;

        /** @brief 返回当前所有重组槽位合计占用的堆内存字节数。 */
        [[nodiscard]] auto MemoryBytes() const noexcept
            -> std::size_t;

        /** @brief 将空闲槽位中超出上限的大缓冲收缩释放，保持极低常驻内存占用。 */
        auto ShrinkIfOversized(std::size_t MaxSlotBytes = 64 * 1024)
            -> void;

    private:
        struct FrameSlot
        {
            bool Active = false;
            std::uint32_t FrameId = 0;
            std::uint32_t FrameBytes = 0;
            std::uint32_t TimestampUs = 0;
            std::uint8_t DataShards = 0;
            std::uint8_t ParityShards = 0;
            std::uint8_t Flags = 0;
            bool Keyframe = false;
            std::size_t ShardSize = 0;
            std::size_t ReceivedCount = 0;
            std::size_t ReceivedData = 0;
            std::uint64_t FirstSeenUs = 0;
            bool NackSent = false;
            std::vector<std::uint8_t> Slab;
            std::vector<std::uint8_t> Parity;
            std::array<bool, ReedSolomonFec::MaxDataShards + ReedSolomonFec::MaxParityShards> Present{};
        };

        /** @brief 固定 12 个可复用的重组槽位，容纳多分块帧的乱序到达。 */
        std::array<FrameSlot, 12> Slots_{};
        /** @brief 淘汰水位线，用于直接丢弃严格落后于乱序容忍窗的旧分片。 */
        std::optional<std::uint32_t> LastDelivered_;
        /** @brief 已交付的最高帧/块号与近 64 序号已交付位图，拦截已交付帧的迟到 FEC 冗余分片。 */
        std::optional<std::uint32_t> HighestDelivered_;
        std::uint64_t DeliveredMask_ = 0;
        /** @brief 淘汰的未完整帧数。 */
        std::uint64_t DroppedFrames_ = 0;
        /** @brief RS-FEC 成功纠错恢复的帧数。 */
        std::uint64_t RecoveredFrames_ = 0;
    };

    /** @brief 高频 UDP 累计指针输入包（20 字节），任意丢包在下一包自动无损追平总位移。 */
    struct FastInputDatagram
    {
        /** @brief 单调递增输入序号。 */
        std::uint32_t Sequence = 0;
        /** @brief 累计原始 X 相对位移。 */
        std::int32_t CumulativeDx = 0;
        /** @brief 累计原始 Y 相对位移。 */
        std::int32_t CumulativeDy = 0;
        /** @brief 最新绝对归一化 X 坐标（HasAbsolute 为真时有效）。 */
        std::uint16_t AbsX = 0;
        /** @brief 最新绝对归一化 Y 坐标（HasAbsolute 为真时有效）。 */
        std::uint16_t AbsY = 0;
        /** @brief 标志位：bit 0 = 绝对坐标有效，bit 1 = 原始相对位移有效。 */
        std::uint8_t Flags = 0;
    };

    inline constexpr std::size_t FastInputDatagramSize = 20;
    inline constexpr std::uint8_t FastInputHasAbsolute = 0x01u;
    inline constexpr std::uint8_t FastInputHasRelative = 0x02u;

    /** @brief 编码 20 字节高频累计输入包。 */
    [[nodiscard]] auto EncodeFastInput(const FastInputDatagram& Datagram)
        -> std::array<std::uint8_t, FastInputDatagramSize>;

    /** @brief 解码 20 字节高频累计输入包。 */
    [[nodiscard]] auto DecodeFastInput(std::span<const std::uint8_t> Bytes)
        -> std::optional<FastInputDatagram>;

    /** @brief 接收端累计输入追平器：把可能乱序/丢包的累计 UDP 包转成精确增量，永不丢视角位移。 */
    class CumulativePointerTracker
    {
    public:
        /** @brief 追平后的单次有效指针更新。 */
        struct Delta
        {
            /** @brief 应注入的原始相对位移 X。 */
            std::int32_t Dx = 0;
            /** @brief 应注入的原始相对位移 Y。 */
            std::int32_t Dy = 0;
            /** @brief 若包含绝对坐标则为最新归一化位置。 */
            std::optional<std::array<std::uint16_t, 2>> Absolute;
        };

        /**
         * @brief 处理到达的高频输入包，忽略乱序旧包并计算与上次状态之间的精确增量。
         * @param Packet 已解码的高频输入包。
         * @return 有效的新增位移；旧包或无变化时返回空值。
         */
        [[nodiscard]] auto Apply(const FastInputDatagram& Packet)
            -> std::optional<Delta>;

        /** @brief 重置累计基准状态。 */
        auto Reset()
            -> void;

    private:
        bool Initialized_ = false;
        std::uint32_t LastSequence_ = 0;
        std::int32_t LastDx_ = 0;
        std::int32_t LastDy_ = 0;
    };

    /** @brief 主机端抓取的硬件光标形状同步消息，供主控端本地 0ms 绘制鼠标。 */
    struct CursorShapeMessage
    {
        /** @brief 光标是否可见。 */
        bool Visible = true;
        /** @brief 宽度，单位像素。 */
        std::uint16_t Width = 0;
        /** @brief 高度，单位像素。 */
        std::uint16_t Height = 0;
        /** @brief 热点 X。 */
        std::uint16_t HotX = 0;
        /** @brief 热点 Y。 */
        std::uint16_t HotY = 0;
        /** @brief 形状内容 FNV-1a 64 位哈希，用于去重避免重复发送。 */
        std::uint64_t ShapeHash = 0;
        /** @brief 预乘 BGRA 像素数据（Width * Height * 4 字节，不可见或仅切换可见性时可为空）。 */
        std::vector<std::uint8_t> BgraPixels;
    };

    /** @brief 计算字节切片的 64 位 FNV-1a 哈希。 */
    [[nodiscard]] auto HashBytes64(std::span<const std::uint8_t> Data) noexcept
        -> std::uint64_t;

    /** @brief 编码硬件光标形状同步包。 */
    [[nodiscard]] auto EncodeCursorShape(const CursorShapeMessage& Message)
        -> std::vector<std::uint8_t>;

    /** @brief 解码硬件光标形状同步包，校验尺寸与长度一致性。 */
    [[nodiscard]] auto DecodeCursorShape(std::span<const std::uint8_t> Bytes)
        -> std::optional<CursorShapeMessage>;
} // namespace lr
