#pragma once

/** @file
 * @brief 独立解耦的 Windows 局域网真息屏远控 Android 手机模块公开接口。
 */

#include <LanRemote/Core/Protocol.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace lr::phone
{
    /** @brief Android 手机被控端专用 TCP 端口（与 PC 45862 完全隔离）。 */
    inline constexpr std::uint16_t PhoneControlPort = 45865;

    /** @brief 发起局域网手机远控会话的连接参数。 */
    struct PhoneConnectOptions
    {
        std::string PhoneName;
        IPv4 Address{};
        std::uint16_t Port = PhoneControlPort;
        Digest ClientFingerprint{};
        std::string ClientName;
        /** @brief 已登录账号的离线局域网密钥；非空时优先走同账号免批准直连。 */
        std::optional<Digest> AccountLanSecret;
        /** @brief 建立会话后是否自动熄灭手机物理屏幕。 */
        bool StartScreenOff = true;
        bool DarkTheme = false;
        void* OwnerWindow = nullptr;
        std::function<void(std::string)> OnStatus;
        std::function<void()> OnClosed;
        /** @brief 工作区商品名或备注，仅用于窗口显示。USB 匹配仍使用 PhoneName。 */
        std::string DisplayName;
    };

    /** @brief 通过 USB/ADB 一键激活手机端真息屏引擎与无线调试权限的结果。 */
    struct AdbActivationResult
    {
        bool Ok = false;
        std::string DeviceModel;
        std::string Message;
    };

    /**
     * @brief 检测已通过 USB 连接的 Android 手机（支持按目标局域网 IP 或设备名精确匹配），
     *        一键授予 WRITE_SECURE_SETTINGS、推送真息屏守护进程 DEX 并后台启动且校验存活。
     */
    [[nodiscard]] auto ActivateUsbPhoneHost(const std::filesystem::path& AppDirectory,
        std::string_view TargetAddress = {}, std::string_view TargetName = {})
        -> AdbActivationResult;

    /** @brief 独立管理单个 PC -> Android 局域网真息屏远控会话与 Win32 控制窗口。 */
    class PhoneController
    {
    public:
        PhoneController();
        ~PhoneController();
        PhoneController(const PhoneController&) = delete;
        PhoneController& operator=(const PhoneController&) = delete;

        /** @brief 异步连接目标 Android 手机并打开独立控制窗口。 */
        auto Connect(PhoneConnectOptions Options)
            -> void;

        /** @brief 主动断开当前手机远控会话并关闭控制窗口（手机自动恢复亮屏）。 */
        auto Disconnect()
            -> void;

        /** @brief 当前是否存在活动中的手机远控窗口或连接。 */
        [[nodiscard]] auto Active() const
            -> bool;

    private:
        struct State;
        std::shared_ptr<State> Impl_;
    };
} // namespace lr::phone
