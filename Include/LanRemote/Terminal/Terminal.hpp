#pragma once

/** @file
 * @brief 提供当前用户拥有的平台伪终端和有界输出回放。
 */
#include <LanRemote/Core/Types.hpp>

#include <memory>
#include <filesystem>
#include <span>

namespace lr::terminal
{
    /** @brief 一次读取的绝对字节位置、内容和子进程退出状态。 */
    struct TerminalOutput
    {
        std::uint64_t Offset = 0;
        Bytes Data;
        bool Ended = false;
    };

    /** @brief 由信令线程操作。管道读写在两个后台线程完成，析构回收整个子进程作业。 */
    class Terminal
    {
    public:
        /** @brief 仅允许交互会话中的普通用户创建 shell。 */
        [[nodiscard]] static auto Available()
            -> bool;
        /** @brief 按字符行列和工作目录创建普通用户 shell，失败时抛出系统异常。 */
        Terminal(unsigned Columns, unsigned Rows, const std::filesystem::path& Directory = {});
        ~Terminal();
        Terminal(const Terminal&) = delete;
        auto operator=(const Terminal&) -> Terminal& = delete;
        /** @brief 将输入复制到有界写队列，拒绝过量或已经结束的会话。 */
        auto Input(std::span<const std::uint8_t> Data)
            -> void;
        /** @brief 修改当前伪终端的字符尺寸。 */
        auto Resize(unsigned Columns, unsigned Rows)
            -> void;
        /** @brief 从已确认位置读取增量。截断时报告首个可读位置。Data 前 Prefix 字节留给调用方填包头，不计入水位。 */
        [[nodiscard]] auto Read(std::uint64_t Offset, std::uint8_t Prefix = 0) const
            -> TerminalOutput;
        /** @brief 返回此次 shell 进程的系统 PID。 */
        [[nodiscard]] auto ProcessId() const
            -> std::uint32_t;
        /** @brief 返回实际启动的 shell 名称，版本可用时同时返回版本。 */
        [[nodiscard]] auto Name() const -> std::string;
        /** @brief 返回已发布输出的字节水位，用于隔离回放与实时键入。 */
        [[nodiscard]] auto OutputSize() const -> std::uint64_t;

    private:
        struct State;
        std::unique_ptr<State> State_;
    };
}
