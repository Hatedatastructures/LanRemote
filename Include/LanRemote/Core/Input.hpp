#pragma once

/** @file
 * @brief 声明输入包、视频坐标和触摸手势状态。
 */

#include <LanRemote/Core/Protocol.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace lr
{
    /** @brief 表示客户端像素坐标中的矩形。 */
    struct Rect
    {
        /** @brief 左边缘的像素坐标。 */
        int X;
        /** @brief 上边缘的像素坐标。 */
        int Y;
        /** @brief 宽度，单位为像素。 */
        int Width;
        /** @brief 高度，单位为像素。 */
        int Height;

        /**
         * @brief 对比两个矩形的坐标和尺寸。
         * @param Other 另一个矩形。
         * @return 四个字段完全相同时返回真。
         */
        bool operator==(const Rect& Other) const = default;

        /**
         * @brief 把矩形内的像素映射到输入协议坐标。
         * @param Px 横坐标。
         * @param Py 纵坐标。
         * @return 归一化坐标，点在矩形外时返回空值。
         */
        [[nodiscard]] auto Map(int Px, int Py) const
            -> std::optional<std::array<std::uint16_t, 2>>;

        /**
         * @brief 把像素限制在矩形边缘内，再映射到输入协议坐标。
         * @param Px 横坐标。
         * @param Py 纵坐标。
         * @return 归一化坐标，矩形为空时返回空值。
         */
        [[nodiscard]] auto MapClamped(int Px, int Py) const
            -> std::optional<std::array<std::uint16_t, 2>>;
    };

    /**
     * @brief 在视口内按视频宽高比居中。
     * @param Viewport 可用像素区域。
     * @param VideoWidth 视频宽度，单位为像素。
     * @param VideoHeight 视频高度，单位为像素。
     * @return 正尺寸输入至少保留一个像素，视口或视频尺寸无效时返回空矩形。
     */
    [[nodiscard]] auto FitVideo(Rect Viewport, unsigned VideoWidth, unsigned VideoHeight)
        -> Rect;

    /** @brief 标识线上的输入包事件类型。 */
    enum class InputKind : std::uint8_t
    {
        /** @brief 移动指针到绝对坐标。 */
        Move = 1,
        /** @brief 按下或松开鼠标按钮。 */
        Button,
        /** @brief 滚动鼠标滚轮。 */
        Wheel,
        /** @brief 按下或松开按键。 */
        Key,
        /** @brief 输入单个 UTF-16 代码单元。 */
        Text,
        /** @brief 释放已按下的输入。 */
        Release,
        /** @brief 按相对偏移移动指针。 */
        RelativeMove,
        /** @brief 更新指针捕获状态。 */
        CaptureCursor,
        /** @brief 选取接收输入的显示目标。 */
        DisplayTarget,
        /** @brief 游戏沉浸模式的原始相对指针增量（不夹紧屏幕边界）。 */
        RawRelativeMove,
        /** @brief 外接手柄按键与轴状态事件（G03，A 为轴/按键通道，B 为有符号 16 位值或按键掩码）。 */
        Gamepad,
        /** @brief 原生多点触控事件：A 高 4 位阶段(1=Down,2=Move,3=Up,4=Cancel) + 低 12 位 X(0..4095)；B 高 4 位触点槽位(0..9) + 低 12 位 Y(0..4095)。 */
        Touch,
        /** @brief 手写笔坐标与按键事件：A 高 4 位阶段(1=Down,2=Move,3=Up,4=Hover) + 低 12 位 X(0..4095)；B 高 4 位标志(bit0=侧键,bit1=橡皮擦) + 低 12 位 Y(0..4095)。 */
        Pen,
        /** @brief 手写笔压感与倾角事件：A=压感(0..1024)；B 高字节=TiltX+90(0..180)，低字节=TiltY+90(0..180)。 */
        PenPressure
    };

    /** @brief 远端操作系统标准硬件光标形状标识（经极速 UDP 通道同步至主控端原生 HCURSOR）。 */
    enum class CursorShapeId : std::uint8_t
    {
        Hidden = 0,
        Arrow = 1,
        IBeam = 2,
        Wait = 3,
        Cross = 4,
        SizeNwSe = 5,
        SizeNeSw = 6,
        SizeWe = 7,
        SizeNs = 8,
        SizeAll = 9,
        No = 10,
        Hand = 11,
        AppStarting = 12,
        Help = 13,
        UpArrow = 14
    };

    /** @brief 表示一条待编码或已解码的输入事件。 */
    struct Input
    {
        /** @brief 决定如何解释两个载荷字段。 */
        InputKind Kind;
        /** @brief 事件的第一个 16 位载荷。 */
        std::uint16_t A = 0;
        /** @brief 事件的第二个 16 位载荷。 */
        std::uint16_t B = 0;
    };

    /** @brief 线上输入包的固定长度字节数组。 */
    using InputPacket = std::array<std::uint8_t, 5>;

    /**
     * @brief 按事件类型和两个大端字段编码输入包。
     * @param Event 要编码的输入事件。
     * @return 五字节输入包。
     */
    [[nodiscard]] auto EncodeInput(Input Event)
        -> InputPacket;

    /**
     * @brief 按输入包的线上约束检查本地事件，避免为了校验而编解码。
     * @param Event 待发送事件。
     * @return 类型和两个载荷字段均合法时返回真。
     */
    [[nodiscard]] auto IsValidInput(Input Event) noexcept
        -> bool;

    /**
     * @brief 验证并解码固定长度的输入包。
     * @param Packet 调用期间借用的完整输入包。
     * @return 有效事件，长度、类型或载荷无效时返回空值。
     */
    [[nodiscard]] auto DecodeInput(std::span<const std::uint8_t> Packet)
        -> std::optional<Input>;

    /**
     * @brief 尝试把相邻的指针移动合并到前一条。
     * @param Previous 待合并的前一条事件。
     * @param Next 后一条事件。
     * @return 合并并更新前一条后返回真，否则保持原值并返回假。
     */
    [[nodiscard]] auto MergePointerMove(Input& Previous, Input Next)
        -> bool;

    /** @brief 标识触点的输入阶段。 */
    enum class TouchPhase
    {
        /** @brief 触点按下。 */
        Down,
        /** @brief 触点移动。 */
        Move,
        /** @brief 触点释放。 */
        Up
    };

    /** @brief 保存一个触点的最新采样。 */
    struct TouchSample
    {
        /** @brief 该触点的标识。 */
        unsigned Id;
        /** @brief 触点在此次采样中的阶段。 */
        TouchPhase Phase;
        /** @brief 客户端横坐标，单位为像素。 */
        int X;
        /** @brief 客户端纵坐标，单位为像素。 */
        int Y;
        /** @brief 采样时间。 */
        Clock::time_point At;
    };

    /** @brief 按到达顺序将一到两个触点转换成鼠标输入。 */
    class TouchGesture
    {
    public:
        /** @brief 保存一次触摸更新产生的有序事件。 */
        struct Events
        {
            /** @brief 固定空间中的事件，前 Count 项有效。 */
            std::array<Input, 4> Values{};
            /** @brief 已写入的事件数。 */
            std::size_t Count = 0;

            /**
             * @brief 在批次末尾追加事件。
             * @param Event 要追加的事件。调用方确保仍有容量。
             */
            auto Add(Input Event)
                -> void
            {
                Values[Count++] = Event;
            }

            /**
             * @brief 查看批次中已写入的事件。
             * @return 借用此批次的事件视图，仅在批次存活期间有效。
             */
            [[nodiscard]] auto Items() const
                -> std::span<const Input>
            {
                return std::span(Values).first(Count);
            }
        };

        /**
         * @brief 按顺序处理一个触摸采样。
         * @param Sample 当前触点状态。
         * @param Video 客户端视频矩形。
         * @param Dpi 客户端每英寸点数。
         * @param Trackpad 为真时生成触控板式相对移动。
         * @return 本次生成的事件。没有可发送输入时返回空批次。
         */
        auto Update(TouchSample Sample, Rect Video, unsigned Dpi, bool Trackpad)
            -> Events;

        /**
         * @brief 判断是否正在跟踪指定触点。
         * @param Id 触点标识。
         * @return 跟踪此触点时返回真。
         */
        [[nodiscard]] auto Contains(unsigned Id) const
            -> bool;

        /**
         * @brief 查询是否有触点正在被跟踪。
         * @return 至少一个触点仍有效时返回真。
         */
        [[nodiscard]] auto Active() const
            -> bool
        {
            return Contacts_[0] || Contacts_[1];
        }

        /** @brief 清除触点、手势和连击状态。 */
        auto Reset()
            -> void
        {
            *this = {};
        }

    private:
        /** @brief 保存触点的起点和最新位置。 */
        struct Contact
        {
            /** @brief 触点标识。 */
            unsigned Id;
            /** @brief 按下时的横坐标。 */
            int StartX;
            /** @brief 按下时的纵坐标。 */
            int StartY;
            /** @brief 最近一次横坐标。 */
            int X;
            /** @brief 最近一次纵坐标。 */
            int Y;
            /** @brief 按下时刻。 */
            Clock::time_point At;
        };

        /**
         * @brief 登记已经通过坐标检查的新触点。
         * @param Sample 新触点采样。
         * @param Trackpad 是否使用触控板交互。
         * @return 转入双指时可能产生的按钮释放事件。
         */
        auto BeginContact(TouchSample Sample, bool Trackpad)
            -> Events;

        /**
         * @brief 按 DPI 缩放位移并保存不足一个输入单位的余量。
         * @param DeltaX 横向像素位移。
         * @param DeltaY 纵向像素位移。
         * @param Scale 非零 DPI 比例。
         * @return 可发送的相对移动，两轴皆不足一个单位时返回空值。
         */
        auto MakeTrackpadMove(int DeltaX, int DeltaY, int Scale)
            -> std::optional<Input>;

        /** @brief 当前跟踪的双触点槽位。 */
        std::array<std::optional<Contact>, 2> Contacts_{};

        /** @brief 未达到一步滚动阈值的位移余量。 */
        int ScrollRemainder_ = 0;
        /** @brief DPI 缩放后不足一个横向单位的余量。 */
        int FractionalX_ = 0;
        /** @brief DPI 缩放后不足一个纵向单位的余量。 */
        int FractionalY_ = 0;

        /** @brief 可用于触发触控板连击拖动的最近轻点时间。 */
        std::optional<Clock::time_point> LastTap_;
        /** @brief 当前单指手势是否起于触控板连击。 */
        bool TapDrag_ = false;
        /** @brief 是否已经发出拖动用的左键按下。 */
        bool Dragged_ = false;
        /** @brief 当前手势是否已被判定为移动。 */
        bool Moved_ = false;
        /** @brief 当前手势是否曾进入双指阶段。 */
        bool TwoFinger_ = false;
    };

    /** @brief 缓存最新指针位置并保持其它输入的发送顺序。 */
    class InputOrder
    {
    public:
        /**
         * @brief 替换待发送的绝对指针位置。
         * @param X 归一化横坐标。
         * @param Y 归一化纵坐标。
         */
        auto UpdatePosition(std::uint16_t X, std::uint16_t Y)
            -> void
        {
            Pending_ = Input{InputKind::Move, X, Y};
        }

        /**
         * @brief 同步发送待处理的位置。
         * @tparam Emitter 接收输入事件的可调用类型。
         * @param Emit 发送回调。回调返回后清除当前位置。
         */
        template<class Emitter>
        auto Flush(Emitter&& Emit)
            -> void
        {
            if (Pending_)
            {
                Emit(*Pending_);
            }
            Pending_.reset();
        }

        /**
         * @brief 同步发送事件，通常先发送待处理位置。
         * @tparam Emitter 接收输入事件的可调用类型。
         * @param Event 当前事件。释放全部输入时丢弃待处理位置。
         * @param Emit 在调用线程上执行的发送回调。
         */
        template<class Emitter>
        auto Now(Input Event, Emitter&& Emit)
            -> void
        {
            if (Event.Kind == InputKind::Release)
            {
                Pending_.reset();
            }
            else
            {
                Flush(Emit);
            }
            Emit(Event);
        }

    private:
        /** @brief 尚未发送的最新绝对位置。 */
        std::optional<Input> Pending_;
    };
} // namespace lr
