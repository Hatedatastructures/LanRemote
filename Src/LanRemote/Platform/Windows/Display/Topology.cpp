#include <LanRemote/Platform/Windows/Display.hpp>
#include <LanRemote/Platform/Windows/Detail/Display/CcdTopology.hpp>

#include <cfgmgr32.h>

#include <algorithm>
#include <array>
#include <climits>
#include <span>
#include <stdexcept>
#include <string_view>

namespace lr::windows
{
    namespace
    {
        auto SourceMode(const DISPLAYCONFIG_PATH_INFO& Path, const detail::DisplayConfiguration& Configuration)
            -> const DISPLAYCONFIG_SOURCE_MODE*
        {
            const auto Index = Path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE
                ? Path.sourceInfo.sourceModeInfoIdx
                : Path.sourceInfo.modeInfoIdx;
            if (Index >= Configuration.Modes.size())
            {
                return nullptr;
            }
            const auto& Mode = Configuration.Modes[Index];
            return Mode.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE &&
                    detail::Same(Mode.adapterId, Path.sourceInfo.adapterId) && Mode.id == Path.sourceInfo.id
                ? &Mode.sourceMode
                : nullptr;
        }

        auto TargetSignal(const DISPLAYCONFIG_PATH_INFO& Path, const detail::DisplayConfiguration& Configuration)
            -> const DISPLAYCONFIG_VIDEO_SIGNAL_INFO*
        {
            const auto Index = Path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE
                ? Path.targetInfo.targetModeInfoIdx
                : Path.targetInfo.modeInfoIdx;
            if (Index >= Configuration.Modes.size())
            {
                return nullptr;
            }
            const auto& Mode = Configuration.Modes[Index];
            return Mode.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET &&
                    detail::Same(Mode.adapterId, Path.targetInfo.adapterId) && Mode.id == Path.targetInfo.id
                ? &Mode.targetMode.targetVideoSignalInfo
                : nullptr;
        }

        auto SameRate(DISPLAYCONFIG_RATIONAL Left, DISPLAYCONFIG_RATIONAL Right) noexcept
            -> bool
        {
            return Left.Numerator == Right.Numerator && Left.Denominator == Right.Denominator;
        }

        auto SameSignal(const DISPLAYCONFIG_VIDEO_SIGNAL_INFO* Left,
            const DISPLAYCONFIG_VIDEO_SIGNAL_INFO* Right) noexcept
            -> bool
        {
            if (!Left || !Right)
            {
                return Left == Right;
            }
            return Left->pixelRate == Right->pixelRate && SameRate(Left->vSyncFreq, Right->vSyncFreq) &&
                SameRate(Left->hSyncFreq, Right->hSyncFreq) && Left->activeSize.cx == Right->activeSize.cx &&
                Left->activeSize.cy == Right->activeSize.cy && Left->totalSize.cx == Right->totalSize.cx &&
                Left->totalSize.cy == Right->totalSize.cy && Left->videoStandard == Right->videoStandard &&
                Left->scanLineOrdering == Right->scanLineOrdering;
        }

        auto HdrState(const detail::Target& Value)
            -> bool
        {
            DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 Color{};
            Color.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2, sizeof(Color),
                Value.Adapter, Value.Id};
            if (DisplayConfigGetDeviceInfo(&Color.header) == ERROR_SUCCESS)
            {
                return Color.activeColorMode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
            }
            DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO Legacy{};
            Legacy.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, sizeof(Legacy),
                Value.Adapter, Value.Id};
            return DisplayConfigGetDeviceInfo(&Legacy.header) == ERROR_SUCCESS &&
                Legacy.advancedColorEnabled && !Legacy.wideColorEnforced && Legacy.bitsPerColorChannel >= 10;
        }

        auto SdrWhite(const detail::Target& Value)
            -> float
        {
            DISPLAYCONFIG_SDR_WHITE_LEVEL Level{};
            Level.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(Level), Value.Adapter,
                Value.Id};
            if (DisplayConfigGetDeviceInfo(&Level.header) != ERROR_SUCCESS || !Level.SDRWhiteLevel)
            {
                return 80.f;
            }
            return std::clamp(static_cast<float>(Level.SDRWhiteLevel) * 0.08f, 80.f, 480.f);
        }

        auto TargetFriendlyName(const detail::Target& Value)
            -> std::string
        {
            DISPLAYCONFIG_TARGET_DEVICE_NAME DeviceName{};
            DeviceName.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(DeviceName),
                Value.Adapter, Value.Id};
            if (DisplayConfigGetDeviceInfo(&DeviceName.header) != ERROR_SUCCESS ||
                !DeviceName.flags.friendlyNameFromEdid || DeviceName.monitorFriendlyDeviceName[0] == L'\0')
            {
                return {};
            }
            const std::wstring_view WideName(DeviceName.monitorFriendlyDeviceName);
            const int Bytes = WideCharToMultiByte(CP_UTF8, 0, WideName.data(),
                static_cast<int>(WideName.size()), nullptr, 0, nullptr, nullptr);
            if (Bytes <= 0)
            {
                return {};
            }
            std::string Out(static_cast<std::size_t>(Bytes), '\0');
            WideCharToMultiByte(CP_UTF8, 0, WideName.data(), static_cast<int>(WideName.size()),
                Out.data(), Bytes, nullptr, nullptr);
            return Out;
        }

        auto IsSudoVdaAdapter(std::wstring Instance)
            -> bool
        {
            if (Instance.empty())
            {
                return false;
            }
            DEVINST Device = 0;
            if (CM_Locate_DevNodeW(&Device, Instance.data(), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS)
            {
                return false;
            }
            // Root-enumerated devices get an instance name such as ROOT\DISPLAY\0000.
            constexpr std::wstring_view HardwareId = LR"(ROOT\SUDOMAKER\SUDOVDA)";
            std::array<wchar_t, 256> Ids{};
            ULONG Type = 0;
            ULONG Bytes = sizeof(Ids);
            if (CM_Get_DevNode_Registry_PropertyW(Device, CM_DRP_HARDWAREID, &Type, Ids.data(), &Bytes, 0) !=
                    CR_SUCCESS ||
                Type != REG_MULTI_SZ || Bytes > sizeof(Ids) || Bytes % sizeof(wchar_t))
            {
                return false;
            }
            const auto End = Ids.data() + Bytes / sizeof(wchar_t);
            for (auto Begin = Ids.data(); Begin != End && *Begin;)
            {
                const auto Next = std::find(Begin, End, L'\0');
                if (Next == End)
                {
                    break;
                }
                if (CompareStringOrdinal(Begin, static_cast<int>(Next - Begin), HardwareId.data(),
                        static_cast<int>(HardwareId.size()), TRUE) == CSTR_EQUAL)
                {
                    return true;
                }
                Begin = Next + 1;
            }
            return false;
        }

        auto IsGameViewerSource(std::wstring_view Source)
            -> bool
        {
            DISPLAY_DEVICEW Adapter{};
            for (DWORD Index = 0;; ++Index)
            {
                Adapter.cb = sizeof(Adapter);
                if (!EnumDisplayDevicesW(nullptr, Index, &Adapter, 0))
                {
                    return false;
                }
                if (Source == Adapter.DeviceName)
                {
                    return std::wstring_view(Adapter.DeviceString) == L"GameViewer Virtual Display Adapter";
                }
            }
        }

        auto ConfigureVirtualPath(DISPLAYCONFIG_PATH_INFO& Path, UINT32 ModeIndex, unsigned RefreshFps) noexcept
            -> void
        {
            if (Path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE)
            {
                Path.sourceInfo.cloneGroupId = DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID;
                Path.sourceInfo.sourceModeInfoIdx = static_cast<UINT16>(ModeIndex);
                Path.targetInfo.desktopModeInfoIdx = DISPLAYCONFIG_PATH_DESKTOP_IMAGE_IDX_INVALID;
                Path.targetInfo.targetModeInfoIdx = DISPLAYCONFIG_PATH_TARGET_MODE_IDX_INVALID;
            }
            else
            {
                Path.sourceInfo.modeInfoIdx = ModeIndex;
                Path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
            }
            Path.flags |= DISPLAYCONFIG_PATH_ACTIVE;
            Path.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
            Path.targetInfo.scaling = DISPLAYCONFIG_SCALING_IDENTITY;
            Path.targetInfo.refreshRate = {RefreshFps, 1};
            Path.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
        }
    } // namespace

    namespace detail
    {
        auto QueryConfiguration(UINT Flags)
            -> std::optional<DisplayConfiguration>
        {
            for (int Retry = 0; Retry < 3; ++Retry)
            {
                UINT Count = 0;
                UINT ModesCount = 0;
                if (GetDisplayConfigBufferSizes(Flags, &Count, &ModesCount) != ERROR_SUCCESS)
                {
                    break;
                }
                DisplayConfiguration Configuration;
                Configuration.Paths.resize(Count);
                Configuration.Modes.resize(ModesCount);
                const auto Result = QueryDisplayConfig(Flags, &Count, Configuration.Paths.data(), &ModesCount,
                    Configuration.Modes.data(), nullptr);
                if (Result == ERROR_SUCCESS)
                {
                    Configuration.Paths.resize(Count);
                    Configuration.Modes.resize(ModesCount);
                    return Configuration;
                }
                if (Result != ERROR_INSUFFICIENT_BUFFER)
                {
                    break;
                }
            }
            return {};
        }

        auto QueryPaths(UINT Flags)
            -> std::optional<std::vector<DISPLAYCONFIG_PATH_INFO>>
        {
            if (auto Configuration = QueryConfiguration(Flags))
            {
                return std::move(Configuration->Paths);
            }
            return {};
        }

        auto ActivePaths()
            -> std::vector<DISPLAYCONFIG_PATH_INFO>
        {
            return QueryPaths(QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE)
                .value_or(std::vector<DISPLAYCONFIG_PATH_INFO>{});
        }

        auto SourceName(const DISPLAYCONFIG_PATH_SOURCE_INFO& Source)
            -> std::wstring
        {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME Value{};
            Value.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(Value), Source.adapterId,
                Source.id};
            if (DisplayConfigGetDeviceInfo(&Value.header) != ERROR_SUCCESS)
            {
                return {};
            }
            return Value.viewGdiDeviceName;
        }

        auto KeepsExistingDisplays(const DisplayConfiguration& Before, const DisplayConfiguration& Current,
            const Target& Owned)
            -> bool
        {
            std::size_t Index = 0;
            for (const auto& Path : Current.Paths)
            {
                if (!(Path.flags & DISPLAYCONFIG_PATH_ACTIVE) || MatchesTarget(Path, Owned))
                {
                    continue;
                }
                if (Index == Before.Paths.size())
                {
                    return false;
                }
                const auto& Old = Before.Paths[Index++];
                if (!MatchesTarget(Path, {Old.targetInfo.adapterId, Old.targetInfo.id}) ||
                    !SameSource(Path, Old) || Path.flags != Old.flags ||
                    Path.targetInfo.rotation != Old.targetInfo.rotation ||
                    Path.targetInfo.scaling != Old.targetInfo.scaling ||
                    Path.targetInfo.scanLineOrdering != Old.targetInfo.scanLineOrdering ||
                    !SameRate(Path.targetInfo.refreshRate, Old.targetInfo.refreshRate) ||
                    !SameSignal(TargetSignal(Old, Before), TargetSignal(Path, Current)))
                {
                    return false;
                }
                const auto* OldMode = SourceMode(Old, Before);
                const auto* Mode = SourceMode(Path, Current);
                if (!OldMode || !Mode || Mode->width != OldMode->width || Mode->height != OldMode->height ||
                    Mode->position.x != OldMode->position.x || Mode->position.y != OldMode->position.y ||
                    Mode->pixelFormat != OldMode->pixelFormat)
                {
                    return false;
                }
            }
            return Index == Before.Paths.size();
        }

        auto ActivateExclusivePrimary(const Target& Owned, const VideoConfig& Desired)
            -> bool
        {
            const auto Current = QueryConfiguration(QDC_ALL_PATHS | ExtensionQuery);
            if (!Current)
            {
                return false;
            }
            for (auto Path : Current->Paths)
            {
                if (!MatchesTarget(Path, Owned) || !Path.targetInfo.targetAvailable)
                {
                    continue;
                }
                DISPLAYCONFIG_MODE_INFO Mode{};
                Mode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
                Mode.id = Path.sourceInfo.id;
                Mode.adapterId = Path.sourceInfo.adapterId;
                Mode.sourceMode = {Desired.MaxWidth, Desired.MaxHeight, DISPLAYCONFIG_PIXELFORMAT_32BPP, {0, 0}};
                ConfigureVirtualPath(Path, 0, Desired.Fps);

                const auto Apply = [&](UINT Flag)
                {
                    return SetDisplayConfig(1, &Path, 1, &Mode,
                        ExtensionApply | SDC_ALLOW_CHANGES | Flag);
                };
                if (Apply(SDC_VALIDATE) == ERROR_SUCCESS && Apply(SDC_APPLY) == ERROR_SUCCESS)
                {
                    return true;
                }
                // 若目标刷新率未直接通过校验，则交由系统匹配并由 Ready() 通过 ChangeDisplaySettingsExW 锁定精确分辨率与帧率
                Path.targetInfo.refreshRate = {0, 0};
                if (Apply(SDC_VALIDATE) == ERROR_SUCCESS && Apply(SDC_APPLY) == ERROR_SUCCESS)
                {
                    return true;
                }
                // 兜底：让 Windows 先独占激活该虚拟屏路径（关闭实体显示器），再由 Ready() 精确设定 W×H@Hz
                if (Path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE)
                {
                    Path.sourceInfo.sourceModeInfoIdx = DISPLAYCONFIG_PATH_SOURCE_MODE_IDX_INVALID;
                }
                else
                {
                    Path.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
                }
                if (SetDisplayConfig(1, &Path, 0, nullptr, ExtensionApply | SDC_ALLOW_CHANGES | SDC_APPLY) ==
                    ERROR_SUCCESS)
                {
                    return true;
                }
            }
            return false;
        }

        auto RestoreSavedConfiguration(const DisplayConfiguration& Saved)
            -> bool
        {
            if (!Saved.Paths.empty())
            {
                auto Paths = Saved.Paths;
                auto Modes = Saved.Modes;
                if (SetDisplayConfig(static_cast<UINT>(Paths.size()), Paths.data(),
                        static_cast<UINT>(Modes.size()), Modes.data(),
                        ExtensionApply | SDC_ALLOW_CHANGES | SDC_APPLY) == ERROR_SUCCESS)
                {
                    return true;
                }
            }
            if (SetDisplayConfig(0, nullptr, 0, nullptr,
                    SDC_APPLY | SDC_TOPOLOGY_INTERNAL | SDC_ALLOW_CHANGES) == ERROR_SUCCESS)
            {
                return true;
            }
            return SetDisplayConfig(0, nullptr, 0, nullptr,
                       SDC_APPLY | SDC_TOPOLOGY_EXTEND | SDC_ALLOW_CHANGES) == ERROR_SUCCESS;
        }

        auto ActivateExtension(const DisplayConfiguration& Before, const Target& Owned,
            const VideoConfig& Desired)
            -> bool
        {
            const auto Current = QueryConfiguration(QDC_ALL_PATHS | ExtensionQuery);
            if (!Current || !KeepsExistingDisplays(Before, *Current, Owned))
            {
                return false;
            }
            auto Paths = Before.Paths;
            POINTL Position{0, 0};
            for (const auto& Path : Paths)
            {
                const auto* Mode = SourceMode(Path, Before);
                if (!Mode)
                {
                    return false;
                }
                const auto Edge = std::int64_t{Mode->position.x} + Mode->width;
                if (Edge > LONG_MAX)
                {
                    return false;
                }
                if (Edge > Position.x)
                {
                    Position = {static_cast<LONG>(Edge), Mode->position.y};
                }
            }
            if (Paths.empty() || Position.x <= 0 || std::int64_t{Position.x} + Desired.MaxWidth > LONG_MAX)
            {
                return false;
            }

            auto Modes = Before.Modes;
            for (auto Path : Current->Paths)
            {
                if (!MatchesTarget(Path, Owned) || !Path.targetInfo.targetAvailable ||
                    std::ranges::any_of(Paths, [&](const auto& Active) { return SameSource(Path, Active); }))
                {
                    continue;
                }
                const auto Index = static_cast<UINT32>(Modes.size());
                if (Index >= DISPLAYCONFIG_PATH_SOURCE_MODE_IDX_INVALID)
                {
                    return false;
                }
                DISPLAYCONFIG_MODE_INFO Mode{};
                Mode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
                Mode.id = Path.sourceInfo.id;
                Mode.adapterId = Path.sourceInfo.adapterId;
                Mode.sourceMode = {Desired.MaxWidth, Desired.MaxHeight, DISPLAYCONFIG_PIXELFORMAT_32BPP,
                    Position};
                Modes.push_back(Mode);
                ConfigureVirtualPath(Path, Index, Desired.Fps);
                Paths.push_back(Path);
                const auto TryActivate = [&](UINT ExtraFlags) -> bool
                {
                    if (SetDisplayConfig(static_cast<UINT>(Paths.size()), Paths.data(),
                            static_cast<UINT>(Modes.size()), Modes.data(),
                            ExtensionApply | ExtraFlags | SDC_VALIDATE) != ERROR_SUCCESS)
                    {
                        return false;
                    }
                    const auto Latest = QueryConfiguration(QDC_ONLY_ACTIVE_PATHS | ExtensionQuery);
                    if (!Latest || !KeepsExistingDisplays(Before, *Latest, Owned))
                    {
                        return false;
                    }
                    if (SetDisplayConfig(static_cast<UINT>(Paths.size()), Paths.data(),
                            static_cast<UINT>(Modes.size()), Modes.data(),
                            ExtensionApply | ExtraFlags | SDC_APPLY) != ERROR_SUCCESS)
                    {
                        throw std::runtime_error("Windows could not activate the virtual extension");
                    }
                    return true;
                };
                if (TryActivate(0))
                {
                    return true;
                }
                // 高刷新率（144/165/240Hz）或 5K/8K 扩展屏若被 CCD 校验拒绝精确刷新率，
                // 回退由驱动默认刷新率激活，随后由 Ready() 经 ChangeDisplaySettingsExW 锁定目标分辨率与帧率。
                Paths.back().targetInfo.refreshRate = {0, 0};
                if (TryActivate(SDC_ALLOW_CHANGES))
                {
                    return true;
                }
                Paths.pop_back();
                Modes.pop_back();
            }
            return false;
        }

        auto SetVirtualHdr(const Target& OwnedTarget, bool Enable)
            -> bool
        {
            DISPLAYCONFIG_SET_ADVANCED_COLOR_STATE Color{};
            Color.header = {DISPLAYCONFIG_DEVICE_INFO_SET_ADVANCED_COLOR_STATE, sizeof(Color),
                OwnedTarget.Adapter, OwnedTarget.Id};
            Color.enableAdvancedColor = Enable ? TRUE : FALSE;
            return DisplayConfigSetDeviceInfo(&Color.header) == ERROR_SUCCESS;
        }

        auto MonitorNamed(const std::wstring& Name)
            -> HMONITOR
        {
            struct Search
            {
                const std::wstring& Name;
                HMONITOR Result = nullptr;
            } Query{Name};

            EnumDisplayMonitors(
                nullptr, nullptr,
                [](HMONITOR Monitor, HDC, LPRECT, LPARAM User) -> BOOL
                {
                    auto& Lookup = *reinterpret_cast<Search*>(User);
                    MONITORINFOEXW Info{};
                    Info.cbSize = sizeof(Info);
                    if (GetMonitorInfoW(Monitor, &Info) && Lookup.Name == Info.szDevice)
                    {
                        Lookup.Result = Monitor;
                    }
                    return Lookup.Result == nullptr;
                },
                reinterpret_cast<LPARAM>(&Query));
            return Query.Result;
        }

        auto ReadMode(HMONITOR Monitor, const Target* Value)
            -> DisplayInfo
        {
            MONITORINFOEXW Info{};
            Info.cbSize = sizeof(Info);
            if (!Monitor || !GetMonitorInfoW(Monitor, &Info))
            {
                return {};
            }
            const auto& MonitorRect = Info.rcMonitor;
            DEVMODEW Mode{};
            Mode.dmSize = sizeof(Mode);
            const bool HasDevMode = EnumDisplaySettingsW(Info.szDevice, ENUM_CURRENT_SETTINGS, &Mode) != FALSE &&
                Mode.dmPelsWidth > 0 && Mode.dmPelsHeight > 0;
            // 始终优先读取 DEVMODE 物理像素尺寸，彻底免疫 DPI 虚拟化导致的虚拟屏分辨率误判
            const int Left = HasDevMode ? static_cast<int>(Mode.dmPosition.x) : static_cast<int>(MonitorRect.left);
            const int Top = HasDevMode ? static_cast<int>(Mode.dmPosition.y) : static_cast<int>(MonitorRect.top);
            const int Width = HasDevMode ? static_cast<int>(Mode.dmPelsWidth)
                                         : static_cast<int>(MonitorRect.right - MonitorRect.left);
            const int Height = HasDevMode ? static_cast<int>(Mode.dmPelsHeight)
                                          : static_cast<int>(MonitorRect.bottom - MonitorRect.top);
            DisplayInfo Result{reinterpret_cast<std::uintptr_t>(Monitor),
                {Left, Top, Width, Height}, Mode.dmDisplayFrequency};
            constexpr std::wstring_view Prefix = LR"(\\.\DISPLAY)";
            const std::wstring_view Name(Info.szDevice);
            if (Name.starts_with(Prefix))
            {
                const auto Number = Name.substr(Prefix.size());
                if (Number.size() <= 5 &&
                    std::ranges::all_of(Number, [](wchar_t C) { return C >= L'0' && C <= L'9'; }))
                {
                    for (const auto Digit : Number)
                    {
                        Result.Id = Result.Id * 10 + static_cast<unsigned>(Digit - L'0');
                    }
                    if (Result.Id > 65535)
                    {
                        Result.Id = 0;
                    }
                }
            }
            Result.Primary = (Info.dwFlags & MONITORINFOF_PRIMARY) != 0;
            if (Value)
            {
                Result.Hdr = HdrState(*Value);
                if (Result.Hdr)
                {
                    Result.SdrWhiteNits = SdrWhite(*Value);
                }
                Result.Name = TargetFriendlyName(*Value);
            }
            return Result;
        }

        auto DeviceInstance(const wchar_t* Path)
            -> std::wstring
        {
            // DEVPKEY_Device_InstanceId from the Windows SDK.
            constexpr DEVPROPKEY Key{
                {0x78c34fc8, 0x104a, 0x4aca, {0x9e, 0xa4, 0x52, 0x4d, 0x52, 0x99, 0x6e, 0x57}}, 256};
            wchar_t Id[MAX_DEVICE_ID_LEN]{};
            DEVPROPTYPE Type{};
            ULONG Bytes = sizeof(Id);
            if (CM_Get_Device_Interface_PropertyW(Path, &Key, &Type, reinterpret_cast<PBYTE>(Id), &Bytes,
                    0) != CR_SUCCESS ||
                Type != DEVPROP_TYPE_STRING || Bytes < sizeof(wchar_t) || Bytes > sizeof(Id))
            {
                return {};
            }
            return {Id, Bytes / sizeof(wchar_t) - 1};
        }

        auto DisplayAdapterInstance(LUID Adapter)
            -> std::wstring
        {
            DISPLAYCONFIG_ADAPTER_NAME Name{};
            Name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME, sizeof(Name), Adapter, 0};
            if (DisplayConfigGetDeviceInfo(&Name.header) != ERROR_SUCCESS)
            {
                return {};
            }
            return DeviceInstance(Name.adapterDevicePath);
        }
    } // namespace detail

    DisplayInfo ReadDisplayInfo(std::uintptr_t Monitor)
    {
        const auto Handle = Monitor ? reinterpret_cast<HMONITOR>(Monitor)
                                    : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFOEXW Info{};
        Info.cbSize = sizeof(Info);
        if (!Handle || !GetMonitorInfoW(Handle, &Info))
        {
            return {};
        }
        const auto GameViewer = IsGameViewerSource(Info.szDevice);
        for (const auto& Path : detail::ActivePaths())
        {
            if (detail::SourceName(Path.sourceInfo) != Info.szDevice)
            {
                continue;
            }
            const detail::Target Value{Path.targetInfo.adapterId, Path.targetInfo.id};
            auto Mode = detail::ReadMode(Handle, &Value);
            if (Path.targetInfo.refreshRate.Denominator > 0)
            {
                const auto Rounded = (std::uint64_t{Path.targetInfo.refreshRate.Numerator} +
                                         Path.targetInfo.refreshRate.Denominator / 2) /
                    Path.targetInfo.refreshRate.Denominator;
                if (Rounded >= 15 && Rounded <= 480)
                {
                    Mode.Refresh = static_cast<unsigned>(Rounded);
                }
            }
            Mode.IsVirtual = GameViewer ||
                Path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL;
            if (!Mode.IsVirtual)
            {
                Mode.IsVirtual = IsSudoVdaAdapter(detail::DisplayAdapterInstance(Path.targetInfo.adapterId));
            }
            return Mode;
        }
        auto Mode = detail::ReadMode(Handle);
        Mode.IsVirtual = GameViewer;
        return Mode;
    }

    DisplayMode DisplayInfo::Mode() const
    {
        return {Id, static_cast<unsigned>(Bounds.Width), static_cast<unsigned>(Bounds.Height), Refresh,
            Primary, Hdr, IsVirtual};
    }

    std::vector<DisplayInfo> ActiveDisplays()
    {
        struct Enumeration
        {
            std::array<HMONITOR, MaxSessionDisplays> Handles{};
            unsigned Count = 0;
        } List;

        EnumDisplayMonitors(
            nullptr, nullptr,
            [](HMONITOR Monitor, HDC, LPRECT, LPARAM User) -> BOOL
            {
                auto& Result = *reinterpret_cast<Enumeration*>(User);
                Result.Handles[Result.Count++] = Monitor;
                return Result.Count < Result.Handles.size();
            },
            reinterpret_cast<LPARAM>(&List));
        std::vector<DisplayInfo> Displays;
        for (auto Monitor : std::span(List.Handles).first(List.Count))
        {
            auto Info = ReadDisplayInfo(reinterpret_cast<std::uintptr_t>(Monitor));
            if (Info.Id && Info.Bounds.Width > 0 && Info.Bounds.Height > 0)
            {
                Displays.push_back(Info);
            }
        }
        std::ranges::sort(Displays, {}, &DisplayInfo::Id);
        return Displays;
    }
} // namespace lr::windows
