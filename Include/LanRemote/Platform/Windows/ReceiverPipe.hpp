#pragma once

/** @file
 * @brief 机器级接收代理的本机控制通道。
 */

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace lr::windows
{
    inline constexpr wchar_t ReceiverPipeName[] = LR"(\\.\pipe\LanRemote.Receiver.1)";

    /** @brief 由命名管道服务端从调用方的 Windows 令牌获取的权限。 */
    enum class ReceiverCaller
    {
        ConsoleUser,
        ConsoleOwner,
        ConsoleAdministrator
    };

    /** @brief 在调用线程处理一条本机请求。 */
    using ReceiverRequest = std::function<std::string(ReceiverCaller, std::string_view)>;

    /**
     * @brief 在当前线程处理本机命名管道请求，直到停止事件触发。
     * @param Stop 调用方拥有的手动复位停止事件（Win32 HANDLE）。
     * @param Dispatch 请求处理函数，调用期间服务端已恢复自身令牌。
     * @return 正常停止时为 ERROR_SUCCESS，监听失败时为 Win32 错误码。
     */
    [[nodiscard]] auto ServeReceiverPipe(void* Stop, const ReceiverRequest& Dispatch) -> std::uint32_t;

    /**
     * @brief 向系统账户持有的接收代理发送一条命令。
     * @param Request 有界的 ASCII 命令与参数。
     * @return 回复文本。服务不可用、身份不匹配或超时时为空。
     */
    [[nodiscard]] auto CallReceiverPipe(std::string_view Request) -> std::optional<std::string>;
}
