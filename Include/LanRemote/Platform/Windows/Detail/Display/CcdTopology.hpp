#pragma once

/** @file
 * @brief Windows 显示拓扑（CCD / DisplayConfig）、监视器与 DPI 缩放内部共享辅助声明。
 */

#include <LanRemote/Platform/Windows/Display.hpp>

#include <windows.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace lr::windows::detail
{
    /** @brief CCD 显示目标标识（适配器 LUID 与目标编号）。 */
    struct Target
    {
        LUID Adapter{};
        UINT Id = 0;
    };

    static_assert(sizeof(Target) == 12);

    /** @brief 保存一次 CCD 查询得到的完整路径和模式表。 */
    struct DisplayConfiguration
    {
        std::vector<DISPLAYCONFIG_PATH_INFO> Paths;
        std::vector<DISPLAYCONFIG_MODE_INFO> Modes;
    };

    inline constexpr UINT ExtensionQuery = QDC_VIRTUAL_MODE_AWARE | QDC_VIRTUAL_REFRESH_RATE_AWARE;
    inline constexpr UINT ExtensionApply =
        SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_VIRTUAL_MODE_AWARE | SDC_VIRTUAL_REFRESH_RATE_AWARE;

    // Windows 通过私有 CCD 源数据包暴露单显示器缩放档位。
    inline constexpr std::array<unsigned, 12> ScaleSteps{
        100, 125, 150, 175, 200, 225, 250, 300, 350, 400, 450, 500};

    /** @brief CCD 私有缩放查询包（相对推荐档位的最小、当前、最大偏移）。 */
    struct ScaleQuery
    {
        DISPLAYCONFIG_DEVICE_INFO_HEADER Header{};
        std::int32_t Min = 0;
        std::int32_t Current = 0;
        std::int32_t Max = 0;
    };

    static_assert(sizeof(ScaleQuery) == 32);

    /** @brief 查询当前系统显示配置快照（带缓冲区不足自动重试）。 */
    [[nodiscard]] auto QueryConfiguration(UINT Flags)
        -> std::optional<DisplayConfiguration>;

    /** @brief 查询指定标志对应的显示路径列表。 */
    [[nodiscard]] auto QueryPaths(UINT Flags)
        -> std::optional<std::vector<DISPLAYCONFIG_PATH_INFO>>;

    /** @brief 返回当前所有活动显示路径。 */
    [[nodiscard]] auto ActivePaths()
        -> std::vector<DISPLAYCONFIG_PATH_INFO>;

    /** @brief 查询显示路径源对应的 GDI 设备名（如 \\.\DISPLAY1）。 */
    [[nodiscard]] auto SourceName(const DISPLAYCONFIG_PATH_SOURCE_INFO& Source)
        -> std::wstring;

    /** @brief 比较两个适配器 LUID 是否相等。 */
    [[nodiscard]] inline auto Same(LUID Left, LUID Right) noexcept
        -> bool
    {
        return Left.LowPart == Right.LowPart && Left.HighPart == Right.HighPart;
    }

    /** @brief 比较两条 CCD 路径是否共享同一显示源。 */
    [[nodiscard]] inline auto SameSource(
        const DISPLAYCONFIG_PATH_INFO& Left, const DISPLAYCONFIG_PATH_INFO& Right) noexcept
        -> bool
    {
        return Same(Left.sourceInfo.adapterId, Right.sourceInfo.adapterId) &&
            Left.sourceInfo.id == Right.sourceInfo.id;
    }

    /** @brief 检查 CCD 路径是否指向指定显示目标。 */
    [[nodiscard]] inline auto MatchesTarget(
        const DISPLAYCONFIG_PATH_INFO& Path, const Target& Value) noexcept
        -> bool
    {
        return Same(Path.targetInfo.adapterId, Value.Adapter) && Path.targetInfo.id == Value.Id;
    }

    /** @brief 确认现有非虚拟显示器的拓扑、模式与时序未被意外改写。 */
    [[nodiscard]] auto KeepsExistingDisplays(const DisplayConfiguration& Before,
        const DisplayConfiguration& Current, const Target& Owned)
        -> bool;

    /** @brief 以独占主屏模式激活指定虚拟显示目标。 */
    [[nodiscard]] auto ActivateExclusivePrimary(const Target& Owned, const VideoConfig& Desired)
        -> bool;

    /** @brief 原子恢复此前保存的实体显示器 CCD 拓扑。 */
    [[nodiscard]] auto RestoreSavedConfiguration(const DisplayConfiguration& Saved)
        -> bool;

    /** @brief 在保留现有显示器拓扑的前提下扩展激活虚拟显示目标。 */
    [[nodiscard]] auto ActivateExtension(const DisplayConfiguration& Before, const Target& Owned,
        const VideoConfig& Desired)
        -> bool;

    /** @brief 切换指定虚拟显示目标的高级色彩（HDR）开关。 */
    [[nodiscard]] auto SetVirtualHdr(const Target& OwnedTarget, bool Enable)
        -> bool;

    /** @brief 按 GDI 设备名查找对应的监视器句柄。 */
    [[nodiscard]] auto MonitorNamed(const std::wstring& Name)
        -> HMONITOR;

    /** @brief 读取监视器的物理像素边界、刷新率及可选 HDR 状态。 */
    [[nodiscard]] auto ReadMode(HMONITOR Monitor, const Target* Value = nullptr)
        -> DisplayInfo;

    /** @brief 读取设备接口路径对应的设备实例 ID。 */
    [[nodiscard]] auto DeviceInstance(const wchar_t* Path)
        -> std::wstring;

    /** @brief 读取 CCD 适配器 LUID 对应的设备实例 ID。 */
    [[nodiscard]] auto DisplayAdapterInstance(LUID Adapter)
        -> std::wstring;

    /** @brief 返回显示信息对应的 GDI 设备名。 */
    [[nodiscard]] auto ScreenDevice(const DisplayInfo& Display)
        -> std::wstring;

    /** @brief 读取单个非克隆显示器的当前及可选 DPI 缩放档位。 */
    [[nodiscard]] auto ReadDisplayScale(const DisplayInfo& Display)
        -> std::optional<ScaleQuery>;

    /** @brief 将指定显示器的 DPI 缩放修改为目标百分比。 */
    [[nodiscard]] auto WriteDisplayScale(const ScaleQuery& Query, unsigned Percent)
        -> bool;
} // namespace lr::windows::detail
