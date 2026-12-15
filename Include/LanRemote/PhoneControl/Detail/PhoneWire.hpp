#pragma once

/** @file
 * @brief PhoneControl 模块私有线协议常量、ECDH P-256 与 AES-256-GCM 加密帧工具声明。
 */

#include <LanRemote/Core/Types.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace lr::phone::detail
{
    inline constexpr std::array<std::uint8_t, 4> HelloMagic{'L', 'R', 'P', 'H'};
    inline constexpr std::uint8_t ProtocolVersion = 1;

    inline constexpr std::uint8_t AuthModeAccount = 1;
    inline constexpr std::uint8_t AuthModeLanShare = 2;

    inline constexpr std::uint8_t StatusOk = 0;
    inline constexpr std::uint8_t StatusBusy = 1;
    inline constexpr std::uint8_t StatusDenied = 2;
    inline constexpr std::uint8_t StatusDaemonMissing = 3;
    inline constexpr std::uint8_t StatusTimeout = 4;

    inline constexpr std::uint8_t MsgStartStream = 0x01;
    inline constexpr std::uint8_t MsgStopStream = 0x02;
    inline constexpr std::uint8_t MsgSetPower = 0x03;
    inline constexpr std::uint8_t MsgTouch = 0x04;
    inline constexpr std::uint8_t MsgKey = 0x05;
    inline constexpr std::uint8_t MsgScroll = 0x06;
    inline constexpr std::uint8_t MsgClipboard = 0x07;
    inline constexpr std::uint8_t MsgKeyframe = 0x08;
    inline constexpr std::uint8_t MsgPing = 0x09;
    inline constexpr std::uint8_t MsgText = 0x0A;
    inline constexpr std::uint8_t MsgStartVirtualDisplay = 0x0D;
    inline constexpr std::uint8_t MsgListApps = 0x0E;
    inline constexpr std::uint8_t MsgLaunchApp = 0x0F;

    inline constexpr std::uint8_t MsgVideoFrame = 0x11;
    inline constexpr std::uint8_t MsgPong = 0x12;
    inline constexpr std::uint8_t MsgError = 0x13;
    inline constexpr std::uint8_t MsgDirectEndpoint = 0x14;
    inline constexpr std::uint8_t MsgAppList = 0x15;
    inline constexpr std::uint8_t MsgResizeVirtualDisplay = 0x16;
    inline constexpr std::uint8_t MsgSetAudio = 0x17;
    inline constexpr std::uint8_t MsgAudioFrame = 0x18;
    inline constexpr std::uint8_t MsgTemporaryDim = 0x19;

    struct PhoneAppEntry
    {
        std::string Label;
        std::string Package;
        std::string Component;
    };

    using Key32 = std::array<std::uint8_t, 32>;
    using EcPub65 = std::array<std::uint8_t, 65>;

    /** @brief 临时 ECDH P-256 密钥对（用于前向安全会话密钥协商）。 */
    class EphemeralEcdh
    {
    public:
        EphemeralEcdh();
        ~EphemeralEcdh();
        EphemeralEcdh(const EphemeralEcdh&) = delete;
        EphemeralEcdh& operator=(const EphemeralEcdh&) = delete;

        [[nodiscard]] auto PublicKey() const
            -> EcPub65;
        [[nodiscard]] auto DeriveSharedSecret(const EcPub65& PeerPublic) const
            -> Key32;

    private:
        struct Impl;
        std::unique_ptr<Impl> Impl_;
    };

    /** @brief 生成 32 字节密码学安全随机数。 */
    [[nodiscard]] auto Random32()
        -> Key32;

    /** @brief 计算绑定双向随机数的同账号局域网 HMAC-SHA256 证明。 */
    [[nodiscard]] auto ComputePhoneAccountProof(const Digest& AccountSecret, const Digest& ClientFp,
        const Digest& ServerFp, const Key32& ServerNonce, const Key32& ClientNonce)
        -> Key32;

    /** @brief 从 ECDH 共享密钥与双方随机数派生定向 AES-256-GCM 密钥（C2S, S2C）。 */
    [[nodiscard]] auto DeriveDirectionalKeys(const Key32& SharedSecret, const Key32& ServerNonce,
        const Key32& ClientNonce)
        -> std::pair<Key32, Key32>;

    /** @brief 使用 AES-256-GCM 加密单帧（密文+16B tag）。 */
    [[nodiscard]] auto EncryptGcmFrame(const Key32& Key, std::uint64_t Seq, std::uint8_t Type,
        std::span<const std::uint8_t> Payload)
        -> Bytes;

    /** @brief 零拷贝原地 AES-256-GCM 解密并验签单帧：复用线程本地 EVP_CIPHER_CTX 与缓冲，返回消息类型并写入 OutPlain[1..]。 */
    [[nodiscard]] auto DecryptGcmFrameInto(const Key32& Key, std::uint64_t Seq,
        std::span<const std::uint8_t> Ciphertext, Bytes& OutPlain)
        -> std::uint8_t;

    struct UsbForwardTunnel
    {
        std::wstring AdbPath;
        std::wstring Serial;
        std::uint16_t LocalPort = 0;
    };

    /** @brief 若目标手机当前同时通过 USB 连接本机，自动建立 adb forward 零抖动高速通道（<1ms RTT）。 */
    [[nodiscard]] auto TryForwardUsbDirectPort(std::string_view TargetAddress, std::string_view TargetName,
        std::uint16_t RemotePort) -> UsbForwardTunnel;
    auto RemoveUsbDirectForward(const UsbForwardTunnel& Tunnel) noexcept -> void;

    class PhoneVideoDecoder;
    /** @brief 触控刚按下时优先返回反馈，连续拖动恢复按源帧时间戳匀速显示。 */
    enum class PhonePacing { Normal, PanelOff, Press };
    [[nodiscard]] auto CreatePhoneDecoder() -> std::shared_ptr<PhoneVideoDecoder>;
    /** @brief 接收线程同步提交一帧，返回 false 时跳过后续依赖帧并请求同步帧。 */
    [[nodiscard]] auto PushPhoneDecoderFrame(const std::shared_ptr<PhoneVideoDecoder>& Dec, void* Hwnd, bool IsHevc,
        bool IsConfig, unsigned Width, unsigned Height, std::uint64_t PtsUs,
        std::span<const std::uint8_t> AnnexB, PhonePacing Pacing, bool KeyFrame) -> bool;
    /** @brief 取走统计窗口内提交成功的新画面数。非 DXGI 输出返回 -1。 */
    [[nodiscard]] auto TakePhonePresents(const std::shared_ptr<PhoneVideoDecoder>& Dec)
        -> int;
    auto ExposePhoneDecoder(const std::shared_ptr<PhoneVideoDecoder>& Dec) -> void;
    auto StopPhoneDecoder(const std::shared_ptr<PhoneVideoDecoder>& Dec) -> void;

    struct PhoneTelemetry
    {
        std::wstring StatusText;
        unsigned VideoWidth = 0;
        unsigned VideoHeight = 0;
        double Fps = 0.0;
        double PresentFps = -1.0;
        double BitrateMbps = 0.0;
        int RttMs = -1;
        bool IsHevc = true;
        bool Connected = false;
        bool ScreenOff = false;
        bool CanScreenOff = false;
        bool CanDim = false;
        bool Dim = false;
        bool UsbFastPath = false;
        bool UdpActive = false;
        unsigned UdpRepairs = 0;
        unsigned UdpLosses = 0;
        bool VirtualDisplayActive = false;
        bool AudioEnabled = true;
        std::uint8_t VirtualPresetIndex = 0; // 0=1080p横屏, 1=2K横屏, 2=1080p竖屏
        unsigned MirrorSourceEdge = 0; // 首帧到达前为 0。
        std::uint8_t TargetFpsSetting = 144;
    };

    struct PhoneWindowCallbacks
    {
        std::function<void(std::uint8_t Action, std::uint16_t NormX, std::uint16_t NormY)> OnTouch;
        std::function<void(std::uint16_t NormX, std::uint16_t NormY, std::int16_t DeltaY)> OnScroll;
        std::function<void(std::uint16_t AndroidKeyCode, std::uint8_t Action, std::uint8_t Meta)> OnKey;
        std::function<void(std::string Text)> OnPasteText;
        std::function<void(bool ScreenOn)> OnTogglePower;
        std::function<void(bool Enable)> OnToggleDim;
        std::function<void(std::uint16_t MaxDim, std::uint8_t Fps, std::uint32_t BitrateKbps)> OnStreamConfig;
        std::function<void(std::uint16_t Width, std::uint16_t Height, std::uint16_t Dpi,
            std::uint8_t Fps, std::uint32_t BitrateKbps)> OnVirtualDisplay;
        std::function<void(std::uint16_t Width, std::uint16_t Height, std::uint16_t Dpi)> OnResizeVirtualDisplay;
        std::function<void(bool Enable)> OnToggleAudio;
        std::function<void()> OnRequestApps;
        std::function<void(std::string Component)> OnLaunchApp;
        std::function<void()> OnRequestKeyframe;
        std::function<void()> OnExpose;
        std::function<void()> OnClosed;
    };

    class PhoneAudioPlayer;
    [[nodiscard]] auto CreatePhoneAudioPlayer() -> std::shared_ptr<PhoneAudioPlayer>;
    auto PushPhoneAudioPcm(const std::shared_ptr<PhoneAudioPlayer>& Player, std::uint16_t SampleRate,
        std::uint8_t Channels, std::span<const std::uint8_t> Pcm16) -> void;
    auto SetPhoneAudioMuted(const std::shared_ptr<PhoneAudioPlayer>& Player, bool Muted) -> void;
    auto StopPhoneAudioPlayer(const std::shared_ptr<PhoneAudioPlayer>& Player) -> void;

    class PhoneWindow;
    [[nodiscard]] auto CreatePhoneWindow(std::wstring Title, bool DarkTheme, PhoneWindowCallbacks Callbacks)
        -> std::shared_ptr<PhoneWindow>;
    [[nodiscard]] auto PhoneWindowRenderHwnd(const std::shared_ptr<PhoneWindow>& Win) -> void*;
    auto UpdatePhoneWindowState(const std::shared_ptr<PhoneWindow>& Win, PhoneTelemetry Telemetry) -> void;
    auto UpdatePhoneAppList(const std::shared_ptr<PhoneWindow>& Win, std::vector<PhoneAppEntry> Apps) -> void;
    auto ClosePhoneWindow(const std::shared_ptr<PhoneWindow>& Win) -> void;

    class PhoneAppDrawer;
    [[nodiscard]] auto CreatePhoneAppDrawer(void* OwnerHwnd, bool DarkTheme,
        std::function<void(std::string Component)> OnSelect) -> std::shared_ptr<PhoneAppDrawer>;
    auto ShowPhoneAppDrawer(PhoneAppDrawer* Drawer, int ScreenX, int ScreenY, unsigned Dpi) -> void;
    auto SetPhoneAppDrawerItems(PhoneAppDrawer* Drawer, const std::vector<PhoneAppEntry>& Apps) -> void;
    auto HidePhoneAppDrawer(PhoneAppDrawer* Drawer) -> void;
    auto IsPhoneAppDrawerVisible(const PhoneAppDrawer* Drawer) -> bool;
} // namespace lr::phone::detail
