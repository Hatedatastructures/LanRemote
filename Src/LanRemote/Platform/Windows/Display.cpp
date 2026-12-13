#include <LanRemote/Platform/Windows/Display.hpp>

#include <map>

#include <windows.h>
#include <cfgmgr32.h>
#include <objbase.h>
#include <winioctl.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>

namespace lr::windows
{
    namespace
    {

        // SudoVDA 0.2 IddCx device interface and request layout.
        constexpr GUID DeviceInterface{0xe5bcc234, 0x1e0c, 0x418a,
            {0xa0, 0xd4, 0xef, 0x8b, 0x75, 0x01, 0x41, 0x4d}};

        constexpr auto ControlCode(unsigned Function)
        {
            return CTL_CODE(FILE_DEVICE_UNKNOWN, Function, METHOD_BUFFERED, FILE_ANY_ACCESS);
        }

        constexpr auto AddDisplay = ControlCode(0x800);
        constexpr auto RemoveDisplay = ControlCode(0x801);
        constexpr auto WatchdogStatus = ControlCode(0x803);
        constexpr auto WatchdogPing = ControlCode(0x888);
        constexpr auto ProtocolVersion = ControlCode(0x8ff);

        struct AddRequest
        {
            UINT Width, Height, RefreshMilliHz;
            GUID Instance;
            char Name[14], Serial[14];
        };

        struct Target
        {
            LUID Adapter{};
            UINT Id = 0;
        };

        static_assert(sizeof(AddRequest) == 56 && sizeof(Target) == 12);

        struct Watchdog
        {
            UINT Timeout = 0, Countdown = 0;
        };

        struct HandleClose
        {
            void operator()(void* Object) const
            {
                if (Object && Object != INVALID_HANDLE_VALUE)
                    CloseHandle(Object);
            }
        };

        using Handle = std::unique_ptr<void, HandleClose>;

        struct DisplayConfiguration
        {
            std::vector<DISPLAYCONFIG_PATH_INFO> Paths;
            std::vector<DISPLAYCONFIG_MODE_INFO> Modes;
        };

        constexpr UINT ExtensionQuery = QDC_VIRTUAL_MODE_AWARE | QDC_VIRTUAL_REFRESH_RATE_AWARE;
        constexpr UINT ExtensionApply =
            SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_VIRTUAL_MODE_AWARE | SDC_VIRTUAL_REFRESH_RATE_AWARE;

        std::optional<DisplayConfiguration> QueryConfiguration(UINT Flags)
        {
            for (int Retry = 0; Retry < 3; ++Retry)
            {
                UINT Count = 0, ModesCount = 0;
                if (GetDisplayConfigBufferSizes(Flags, &Count, &ModesCount) != ERROR_SUCCESS)
                    break;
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
                    break;
            }
            return {};
        }

        std::optional<std::vector<DISPLAYCONFIG_PATH_INFO>> QueryPaths(UINT Flags)
        {
            if (auto Configuration = QueryConfiguration(Flags))
                return std::move(Configuration->Paths);
            return {};
        }

        std::vector<DISPLAYCONFIG_PATH_INFO> ActivePaths()
        {
            return QueryPaths(QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE)
                .value_or(std::vector<DISPLAYCONFIG_PATH_INFO>{});
        }

        std::wstring SourceName(const DISPLAYCONFIG_PATH_SOURCE_INFO& Source)
        {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME Value{};
            Value.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(Value), Source.adapterId,
                Source.id};
            if (DisplayConfigGetDeviceInfo(&Value.header) != ERROR_SUCCESS)
                return {};
            return Value.viewGdiDeviceName;
        }

        bool Same(LUID Left, LUID Right)
        {
            return Left.LowPart == Right.LowPart && Left.HighPart == Right.HighPart;
        }

        bool SameSource(const DISPLAYCONFIG_PATH_INFO& Left, const DISPLAYCONFIG_PATH_INFO& Right)
        {
            return Same(Left.sourceInfo.adapterId, Right.sourceInfo.adapterId) &&
                Left.sourceInfo.id == Right.sourceInfo.id;
        }

        bool MatchesTarget(const DISPLAYCONFIG_PATH_INFO& Path, const Target& Target)
        {
            return Same(Path.targetInfo.adapterId, Target.Adapter) && Path.targetInfo.id == Target.Id;
        }

        const DISPLAYCONFIG_SOURCE_MODE* SourceMode(const DISPLAYCONFIG_PATH_INFO& Path,
            const DisplayConfiguration& Configuration)
        {
            const auto Index = Path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE
                ? Path.sourceInfo.sourceModeInfoIdx
                : Path.sourceInfo.modeInfoIdx;
            if (Index >= Configuration.Modes.size())
                return nullptr;
            const auto& Mode = Configuration.Modes[Index];
            return Mode.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE &&
                    Same(Mode.adapterId, Path.sourceInfo.adapterId) && Mode.id == Path.sourceInfo.id
                ? &Mode.sourceMode
                : nullptr;
        }

        const DISPLAYCONFIG_VIDEO_SIGNAL_INFO* TargetSignal(const DISPLAYCONFIG_PATH_INFO& Path,
            const DisplayConfiguration& Configuration)
        {
            const auto Index = Path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE
                ? Path.targetInfo.targetModeInfoIdx
                : Path.targetInfo.modeInfoIdx;
            if (Index >= Configuration.Modes.size())
                return nullptr;
            const auto& Mode = Configuration.Modes[Index];
            return Mode.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET &&
                    Same(Mode.adapterId, Path.targetInfo.adapterId) && Mode.id == Path.targetInfo.id
                ? &Mode.targetMode.targetVideoSignalInfo
                : nullptr;
        }

        bool SameRate(DISPLAYCONFIG_RATIONAL Left, DISPLAYCONFIG_RATIONAL Right)
        {
            return Left.Numerator == Right.Numerator && Left.Denominator == Right.Denominator;
        }

        bool SameSignal(const DISPLAYCONFIG_VIDEO_SIGNAL_INFO* Left,
            const DISPLAYCONFIG_VIDEO_SIGNAL_INFO* Right)
        {
            if (!Left || !Right)
                return Left == Right;
            return Left->pixelRate == Right->pixelRate && SameRate(Left->vSyncFreq, Right->vSyncFreq) &&
                SameRate(Left->hSyncFreq, Right->hSyncFreq) && Left->activeSize.cx == Right->activeSize.cx &&
                Left->activeSize.cy == Right->activeSize.cy && Left->totalSize.cx == Right->totalSize.cx &&
                Left->totalSize.cy == Right->totalSize.cy && Left->videoStandard == Right->videoStandard &&
                Left->scanLineOrdering == Right->scanLineOrdering;
        }

        bool KeepsExistingDisplays(const DisplayConfiguration& Before, const DisplayConfiguration& Current,
            const Target& Owned)
        {
            std::size_t Index = 0;
            for (const auto& Path : Current.Paths)
            {
                if (!(Path.flags & DISPLAYCONFIG_PATH_ACTIVE) || MatchesTarget(Path, Owned))
                    continue;
                if (Index == Before.Paths.size())
                    return false;
                const auto& Old = Before.Paths[Index++];
                if (!MatchesTarget(Path, {Old.targetInfo.adapterId, Old.targetInfo.id}) ||
                    !SameSource(Path, Old) || Path.flags != Old.flags ||
                    Path.targetInfo.rotation != Old.targetInfo.rotation ||
                    Path.targetInfo.scaling != Old.targetInfo.scaling ||
                    Path.targetInfo.scanLineOrdering != Old.targetInfo.scanLineOrdering ||
                    !SameRate(Path.targetInfo.refreshRate, Old.targetInfo.refreshRate) ||
                    !SameSignal(TargetSignal(Old, Before), TargetSignal(Path, Current)))
                    return false;
                const auto* OldMode = SourceMode(Old, Before);
                const auto* Mode = SourceMode(Path, Current);
                if (!OldMode || !Mode || Mode->width != OldMode->width || Mode->height != OldMode->height ||
                    Mode->position.x != OldMode->position.x || Mode->position.y != OldMode->position.y ||
                    Mode->pixelFormat != OldMode->pixelFormat)
                    return false;
            }
            return Index == Before.Paths.size();
        }

        bool ActivateExclusivePrimary(const Target& Owned, const VideoConfig& Desired)
        {
            const auto Current = QueryConfiguration(QDC_ALL_PATHS | ExtensionQuery);
            if (!Current)
                return false;
            for (auto Path : Current->Paths)
            {
                if (!MatchesTarget(Path, Owned) || !Path.targetInfo.targetAvailable)
                    continue;
                DISPLAYCONFIG_MODE_INFO Mode{};
                Mode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
                Mode.id = Path.sourceInfo.id;
                Mode.adapterId = Path.sourceInfo.adapterId;
                Mode.sourceMode = {Desired.MaxWidth, Desired.MaxHeight, DISPLAYCONFIG_PIXELFORMAT_32BPP, {0, 0}};

                if (Path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE)
                {
                    Path.sourceInfo.cloneGroupId = DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID;
                    Path.sourceInfo.sourceModeInfoIdx = 0;
                    Path.targetInfo.desktopModeInfoIdx = DISPLAYCONFIG_PATH_DESKTOP_IMAGE_IDX_INVALID;
                    Path.targetInfo.targetModeInfoIdx = DISPLAYCONFIG_PATH_TARGET_MODE_IDX_INVALID;
                }
                else
                {
                    Path.sourceInfo.modeInfoIdx = 0;
                    Path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
                }
                Path.flags |= DISPLAYCONFIG_PATH_ACTIVE;
                Path.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
                Path.targetInfo.scaling = DISPLAYCONFIG_SCALING_IDENTITY;
                Path.targetInfo.refreshRate = {Desired.Fps, 1};
                Path.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;

                const auto Apply = [&](UINT Flag)
                {
                    return SetDisplayConfig(1, &Path, 1, &Mode,
                        ExtensionApply | SDC_ALLOW_CHANGES | Flag);
                };
                if (Apply(SDC_VALIDATE) == ERROR_SUCCESS && Apply(SDC_APPLY) == ERROR_SUCCESS)
                    return true;
                // 若目标刷新率未直接通过校验，则交由系统匹配并由 Ready() 通过 ChangeDisplaySettingsExW 锁定精确分辨率与帧率
                Path.targetInfo.refreshRate = {0, 0};
                if (Apply(SDC_VALIDATE) == ERROR_SUCCESS && Apply(SDC_APPLY) == ERROR_SUCCESS)
                    return true;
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
                    return true;
            }
            return false;
        }

        bool RestoreSavedConfiguration(const DisplayConfiguration& Saved)
        {
            if (!Saved.Paths.empty())
            {
                auto Paths = Saved.Paths;
                auto Modes = Saved.Modes;
                if (SetDisplayConfig(static_cast<UINT>(Paths.size()), Paths.data(),
                        static_cast<UINT>(Modes.size()), Modes.data(),
                        ExtensionApply | SDC_ALLOW_CHANGES | SDC_APPLY) == ERROR_SUCCESS)
                    return true;
            }
            if (SetDisplayConfig(0, nullptr, 0, nullptr,
                    SDC_APPLY | SDC_TOPOLOGY_INTERNAL | SDC_ALLOW_CHANGES) == ERROR_SUCCESS)
                return true;
            return SetDisplayConfig(0, nullptr, 0, nullptr,
                       SDC_APPLY | SDC_TOPOLOGY_EXTEND | SDC_ALLOW_CHANGES) == ERROR_SUCCESS;
        }

        bool ActivateExtension(const DisplayConfiguration& Before, const Target& Owned,
            const VideoConfig& Desired)
        {
            const auto Current = QueryConfiguration(QDC_ALL_PATHS | ExtensionQuery);
            if (!Current || !KeepsExistingDisplays(Before, *Current, Owned))
                return false;
            auto Paths = Before.Paths;
            POINTL Position{0, 0};
            for (const auto& Path : Paths)
            {
                const auto* Mode = SourceMode(Path, Before);
                if (!Mode)
                    return false;
                const auto Edge = std::int64_t{Mode->position.x} + Mode->width;
                if (Edge > LONG_MAX)
                    return false;
                if (Edge > Position.x)
                    Position = {static_cast<LONG>(Edge), Mode->position.y};
            }
            if (Paths.empty() || Position.x <= 0 || std::int64_t{Position.x} + Desired.MaxWidth > LONG_MAX)
                return false;

            auto Modes = Before.Modes;
            for (auto Path : Current->Paths)
            {
                if (!MatchesTarget(Path, Owned) || !Path.targetInfo.targetAvailable ||
                    std::ranges::any_of(Paths, [&](const auto& Active) { return SameSource(Path, Active); }))
                    continue;
                const auto Index = static_cast<UINT32>(Modes.size());
                if (Index >= DISPLAYCONFIG_PATH_SOURCE_MODE_IDX_INVALID)
                    return false;
                DISPLAYCONFIG_MODE_INFO Mode{};
                Mode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
                Mode.id = Path.sourceInfo.id;
                Mode.adapterId = Path.sourceInfo.adapterId;
                Mode.sourceMode = {Desired.MaxWidth, Desired.MaxHeight, DISPLAYCONFIG_PIXELFORMAT_32BPP,
                    Position};
                Modes.push_back(Mode);

                if (Path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE)
                {
                    Path.sourceInfo.cloneGroupId = DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID;
                    Path.sourceInfo.sourceModeInfoIdx = static_cast<UINT16>(Index);
                    Path.targetInfo.desktopModeInfoIdx = DISPLAYCONFIG_PATH_DESKTOP_IMAGE_IDX_INVALID;
                    Path.targetInfo.targetModeInfoIdx = DISPLAYCONFIG_PATH_TARGET_MODE_IDX_INVALID;
                }
                else
                {
                    Path.sourceInfo.modeInfoIdx = Index;
                    Path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
                }
                Path.flags |= DISPLAYCONFIG_PATH_ACTIVE;
                Path.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
                Path.targetInfo.scaling = DISPLAYCONFIG_SCALING_IDENTITY;
                Path.targetInfo.refreshRate = {Desired.Fps, 1};
                Path.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
                Paths.push_back(Path);
                const auto Apply = [&](UINT Flag)
                {
                    return SetDisplayConfig(static_cast<UINT>(Paths.size()), Paths.data(),
                        static_cast<UINT>(Modes.size()), Modes.data(), ExtensionApply | Flag);
                };
                if (Apply(SDC_VALIDATE) == ERROR_SUCCESS)
                {
                    const auto Latest = QueryConfiguration(QDC_ONLY_ACTIVE_PATHS | ExtensionQuery);
                    if (!Latest || !KeepsExistingDisplays(Before, *Latest, Owned))
                        return false;
                    if (Apply(SDC_APPLY) != ERROR_SUCCESS)
                        throw std::runtime_error("Windows could not activate the virtual extension");
                    return true;
                }
                Paths.pop_back();
                Modes.pop_back();
            }
            return false;
        }

        bool SetVirtualHdr(const Target& OwnedTarget, bool Enable)
        {
            DISPLAYCONFIG_SET_ADVANCED_COLOR_STATE Color{};
            Color.header = {DISPLAYCONFIG_DEVICE_INFO_SET_ADVANCED_COLOR_STATE, sizeof(Color),
                OwnedTarget.Adapter, OwnedTarget.Id};
            Color.enableAdvancedColor = Enable ? TRUE : FALSE;
            return DisplayConfigSetDeviceInfo(&Color.header) == ERROR_SUCCESS;
        }

        bool HdrState(const Target& Target)
        {
            DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 Color{};
            Color.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2, sizeof(Color),
                Target.Adapter, Target.Id};
            if (DisplayConfigGetDeviceInfo(&Color.header) == ERROR_SUCCESS)
            {
                return Color.activeColorMode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
            }
            DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO Legacy{};
            Legacy.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, sizeof(Legacy),
                Target.Adapter, Target.Id};
            return DisplayConfigGetDeviceInfo(&Legacy.header) == ERROR_SUCCESS &&
                Legacy.advancedColorEnabled && !Legacy.wideColorEnforced && Legacy.bitsPerColorChannel >= 10;
        }

        float SdrWhite(const Target& Target)
        {
            DISPLAYCONFIG_SDR_WHITE_LEVEL Value{};
            Value.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(Value), Target.Adapter,
                Target.Id};
            if (DisplayConfigGetDeviceInfo(&Value.header) != ERROR_SUCCESS || !Value.SDRWhiteLevel)
                return 80.f;
            return std::clamp(static_cast<float>(Value.SDRWhiteLevel) * 0.08f, 80.f, 480.f);
        }

        HMONITOR MonitorNamed(const std::wstring& Name)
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
                        Lookup.Result = Monitor;
                    return Lookup.Result == nullptr;
                },
                reinterpret_cast<LPARAM>(&Query));
            return Query.Result;
        }

        DisplayInfo ReadMode(HMONITOR Monitor, const Target* Target = nullptr)
        {
            MONITORINFOEXW Info{};
            Info.cbSize = sizeof(Info);
            if (!Monitor || !GetMonitorInfoW(Monitor, &Info))
                return {};
            const auto& Rect = Info.rcMonitor;
            DEVMODEW Mode{};
            Mode.dmSize = sizeof(Mode);
            const bool HasDevMode = EnumDisplaySettingsW(Info.szDevice, ENUM_CURRENT_SETTINGS, &Mode) != FALSE &&
                Mode.dmPelsWidth > 0 && Mode.dmPelsHeight > 0;
            // 始终优先读取 DEVMODE 物理像素尺寸，彻底免疫 DPI 虚拟化导致的虚拟屏分辨率误判
            const int Left = HasDevMode ? static_cast<int>(Mode.dmPosition.x) : static_cast<int>(Rect.left);
            const int Top = HasDevMode ? static_cast<int>(Mode.dmPosition.y) : static_cast<int>(Rect.top);
            const int Width = HasDevMode ? static_cast<int>(Mode.dmPelsWidth) : static_cast<int>(Rect.right - Rect.left);
            const int Height = HasDevMode ? static_cast<int>(Mode.dmPelsHeight) : static_cast<int>(Rect.bottom - Rect.top);
            DisplayInfo Result{reinterpret_cast<std::uintptr_t>(Monitor),
                {Left, Top, Width, Height},
                Mode.dmDisplayFrequency};
            constexpr std::wstring_view Prefix = LR"(\\.\DISPLAY)";
            const std::wstring_view Name(Info.szDevice);
            if (Name.starts_with(Prefix))
            {
                const auto Number = Name.substr(Prefix.size());
                if (Number.size() <= 5 &&
                    std::ranges::all_of(Number, [](wchar_t C) { return C >= L'0' && C <= L'9'; }))
                {
                    for (const auto Digit : Number)
                        Result.Id = Result.Id * 10 + static_cast<unsigned>(Digit - L'0');
                    if (Result.Id > 65535)
                        Result.Id = 0;
                }
            }
            Result.Primary = (Info.dwFlags & MONITORINFOF_PRIMARY) != 0;
            if (Target)
            {
                Result.Hdr = HdrState(*Target);
                if (Result.Hdr)
                    Result.SdrWhiteNits = SdrWhite(*Target);
            }
            return Result;
        }

        std::wstring DriverPath()
        {
            auto Guid = DeviceInterface;
            constexpr auto Present = CM_GET_DEVICE_INTERFACE_LIST_PRESENT;
            for (int Attempt = 0; Attempt < 3; ++Attempt)
            {
                ULONG Size = 0;
                if (CM_Get_Device_Interface_List_SizeW(&Size, &Guid, nullptr, Present) != CR_SUCCESS)
                    break;
                if (Size <= 1)
                    throw VirtualDisplayError(DisplayStatus::DriverMissing);
                std::vector<wchar_t> Paths(Size);
                const auto Result =
                    CM_Get_Device_Interface_ListW(&Guid, nullptr, Paths.data(), Size, Present);
                if (Result == CR_BUFFER_SMALL)
                    continue;
                if (Result != CR_SUCCESS)
                    break;
                const std::wstring First = Paths.data();
                if (First.empty())
                    throw VirtualDisplayError(DisplayStatus::DriverMissing);
                // One exclusive handle cannot protect other adapters in the driver's shared watchdog.
                if (First.size() + 1 >= Paths.size() || Paths[First.size() + 1] != L'\0')
                    throw VirtualDisplayError(DisplayStatus::DriverBusy);
                return First;
            }
            throw VirtualDisplayError(DisplayStatus::DriverUnavailable);
        }

        std::wstring DeviceInstance(const wchar_t* Path)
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
                return {};
            return {Id, Bytes / sizeof(wchar_t) - 1};
        }

        std::wstring DisplayAdapterInstance(LUID Adapter)
        {
            DISPLAYCONFIG_ADAPTER_NAME Name{};
            Name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME, sizeof(Name), Adapter, 0};
            if (DisplayConfigGetDeviceInfo(&Name.header) != ERROR_SUCCESS)
                return {};
            return DeviceInstance(Name.adapterDevicePath);
        }

        bool IsSudoVdaAdapter(std::wstring Instance)
        {
            if (Instance.empty())
                return false;
            DEVINST Device = 0;
            if (CM_Locate_DevNodeW(&Device, Instance.data(), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS)
                return false;
            // Root-enumerated devices get an instance name such as ROOT\DISPLAY\0000.
            constexpr std::wstring_view HardwareId = LR"(ROOT\SUDOMAKER\SUDOVDA)";
            std::array<wchar_t, 256> Ids{};
            ULONG Type = 0, Bytes = sizeof(Ids);
            if (CM_Get_DevNode_Registry_PropertyW(Device, CM_DRP_HARDWAREID, &Type, Ids.data(), &Bytes, 0) !=
                    CR_SUCCESS ||
                Type != REG_MULTI_SZ || Bytes > sizeof(Ids) || Bytes % sizeof(wchar_t))
                return false;
            const auto End = Ids.data() + Bytes / sizeof(wchar_t);
            for (auto Begin = Ids.data(); Begin != End && *Begin;)
            {
                const auto Next = std::find(Begin, End, L'\0');
                if (Next == End)
                    break;
                if (CompareStringOrdinal(Begin, static_cast<int>(Next - Begin), HardwareId.data(),
                        static_cast<int>(HardwareId.size()), TRUE) == CSTR_EQUAL)
                    return true;
                Begin = Next + 1;
            }
            return false;
        }

        bool IsGameViewerSource(std::wstring_view Source)
        {
            DISPLAY_DEVICEW Adapter{};
            for (DWORD Index = 0;; ++Index)
            {
                Adapter.cb = sizeof(Adapter);
                if (!EnumDisplayDevicesW(nullptr, Index, &Adapter, 0))
                    return false;
                if (Source == Adapter.DeviceName)
                {
                    return std::wstring_view(Adapter.DeviceString) == L"GameViewer Virtual Display Adapter";
                }
            }
        }

        void RequireUnusedAdapter(const std::wstring& Driver)
        {
            const auto Instance = DeviceInstance(Driver.c_str());
            const auto Paths = QueryPaths(QDC_ALL_PATHS | QDC_VIRTUAL_MODE_AWARE);
            if (Instance.empty() || !Paths)
                throw VirtualDisplayError(DisplayStatus::DriverUnavailable);
            bool Unknown = false;
            for (const auto& Path : *Paths)
            {
                if (!Path.targetInfo.targetAvailable && !(Path.flags & DISPLAYCONFIG_PATH_ACTIVE))
                    continue;
                const auto Adapter = DisplayAdapterInstance(Path.targetInfo.adapterId);
                if (Adapter.empty())
                    Unknown = true;
                else if (CompareStringOrdinal(Instance.c_str(), -1, Adapter.c_str(), -1, TRUE) == CSTR_EQUAL)
                    throw VirtualDisplayError(DisplayStatus::DriverBusy);
            }
            if (Unknown)
                throw VirtualDisplayError(DisplayStatus::DriverUnavailable);
        }

        bool Ioctl(HANDLE DeviceHandle, DWORD Code, void* In, DWORD InSize, void* Out, DWORD OutSize)
        {
            Handle Event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            if (!Event)
                return false;
            OVERLAPPED Request{};
            Request.hEvent = Event.get();
            DWORD Received = 0;
            if (!DeviceIoControl(DeviceHandle, Code, In, InSize, Out, OutSize, &Received, &Request))
            {
                if (GetLastError() != ERROR_IO_PENDING)
                    return false;
                if (!GetOverlappedResultEx(DeviceHandle, &Request, &Received, 1200, FALSE))
                {
                    CancelIoEx(DeviceHandle, &Request);
                    if (!GetOverlappedResult(DeviceHandle, &Request, &Received, TRUE))
                        return false;
                }
            }
            return Received == OutSize;
        }

        bool CompatibleDriver(HANDLE Driver, Watchdog& Watchdog)
        {
            std::array<std::uint8_t, 4> Version{};
            return Driver &&
                Ioctl(Driver, ProtocolVersion, nullptr, 0, Version.data(),
                    static_cast<DWORD>(Version.size())) &&
                Version[0] == 0 && Version[1] == 2 &&
                Ioctl(Driver, WatchdogStatus, nullptr, 0, &Watchdog, sizeof(Watchdog)) &&
                Watchdog.Timeout > 0;
        }

        Handle ReserveVirtualDriver(Watchdog& Watchdog)
        {
            const auto Path = DriverPath();
            const auto Raw = CreateFileW(Path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (Raw == INVALID_HANDLE_VALUE)
            {
                const auto Error = GetLastError();
                throw VirtualDisplayError(Error == ERROR_SHARING_VIOLATION || Error == ERROR_BUSY
                        ? DisplayStatus::DriverBusy
                        : DisplayStatus::DriverUnavailable);
            }
            Handle Driver(Raw);
            RequireUnusedAdapter(Path);
            if (!CompatibleDriver(Driver.get(), Watchdog))
                throw VirtualDisplayError(DisplayStatus::DriverIncompatible);
            return Driver;
        }

        bool MatchesMode(const DisplayInfo& Info, const VideoConfig& Mode, unsigned AppliedRefresh = 0)
        {
            const int Dw = std::abs(Info.Bounds.Width - static_cast<int>(Mode.MaxWidth));
            const int Dh = std::abs(Info.Bounds.Height - static_cast<int>(Mode.MaxHeight));
            // 兼容非 8 像素对齐的手机物理分辨率（如一加 2772×1240），允许 SudoVDA EDID 对齐在 <=16px 内
            if (Dw > 16 || Dh > 16)
            {
                return false;
            }
            if (AppliedRefresh && std::abs(static_cast<int>(Info.Refresh) - static_cast<int>(AppliedRefresh)) <= 2)
            {
                return true;
            }
            return std::abs(static_cast<int>(Info.Refresh) - static_cast<int>(Mode.Fps)) <= 2;
        }

        std::optional<DEVMODEW> ReportedMode(const std::wstring& Name, const VideoConfig& Mode)
        {
            std::optional<DEVMODEW> ExactBest;
            int ExactScore = 100000;
            std::optional<DEVMODEW> NearBest;
            int NearScore = 100000;
            for (DWORD Index = 0; Index < 2048; ++Index)
            {
                DEVMODEW Value{};
                Value.dmSize = sizeof(Value);
                if (!EnumDisplaySettingsExW(Name.c_str(), Index, &Value, 0))
                    break;
                const int Dw = std::abs(static_cast<int>(Value.dmPelsWidth) - static_cast<int>(Mode.MaxWidth));
                const int Dh = std::abs(static_cast<int>(Value.dmPelsHeight) - static_cast<int>(Mode.MaxHeight));
                if (Dw > 16 || Dh > 16)
                    continue;
                const int Freq = static_cast<int>(Value.dmDisplayFrequency);
                const int Want = static_cast<int>(Mode.Fps);
                const int Dist = std::abs(Freq - Want);
                const int FreqScore = Freq <= Want ? Dist : Dist + 1000;
                if (Dw == 0 && Dh == 0)
                {
                    if (Dist <= 1)
                    {
                        Value.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
                        return Value;
                    }
                    if (!ExactBest || FreqScore < ExactScore)
                    {
                        Value.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
                        ExactBest = Value;
                        ExactScore = FreqScore;
                    }
                }
                else
                {
                    const int Score = (Dw + Dh) * 2000 + FreqScore;
                    if (!NearBest || Score < NearScore)
                    {
                        Value.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
                        NearBest = Value;
                        NearScore = Score;
                    }
                }
            }
            return ExactBest ? ExactBest : NearBest;
        }

    } // namespace

    DisplayInfo ReadDisplayInfo(std::uintptr_t Monitor)
    {
        const auto Handle = Monitor ? reinterpret_cast<HMONITOR>(Monitor)
                                    : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFOEXW Info{};
        Info.cbSize = sizeof(Info);
        if (!Handle || !GetMonitorInfoW(Handle, &Info))
            return {};
        const auto GameViewer = IsGameViewerSource(Info.szDevice);
        for (const auto& Path : ActivePaths())
        {
            if (SourceName(Path.sourceInfo) != Info.szDevice)
                continue;
            const Target Target{Path.targetInfo.adapterId, Path.targetInfo.id};
            auto Mode = ReadMode(Handle, &Target);
            if (Path.targetInfo.refreshRate.Denominator > 0)
            {
                const auto Rounded = (std::uint64_t{Path.targetInfo.refreshRate.Numerator} +
                                         Path.targetInfo.refreshRate.Denominator / 2) /
                    Path.targetInfo.refreshRate.Denominator;
                if (Rounded >= 15 && Rounded <= 480)
                    Mode.Refresh = static_cast<unsigned>(Rounded);
            }
            Mode.IsVirtual = GameViewer ||
                Path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL;
            if (!Mode.IsVirtual)
                Mode.IsVirtual = IsSudoVdaAdapter(DisplayAdapterInstance(Path.targetInfo.adapterId));
            return Mode;
        }
        auto Mode = ReadMode(Handle);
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
                Displays.push_back(Info);
        }
        std::ranges::sort(Displays, {}, &DisplayInfo::Id);
        return Displays;
    }

    namespace
    {
        std::wstring ScreenDevice(const DisplayInfo& Display)
        {
            MONITORINFOEXW Mode{sizeof(Mode)};
            if (!Display.Monitor || !GetMonitorInfoW(reinterpret_cast<HMONITOR>(Display.Monitor), &Mode))
                return {};
            return Mode.szDevice;
        }

        std::optional<DEVMODEW> ScreenMode(const std::wstring& Device, DWORD Index)
        {
            DEVMODEW Mode{};
            Mode.dmSize = sizeof(Mode);
            if (Device.empty() || !EnumDisplaySettingsExW(Device.c_str(), Index, &Mode, 0))
                return {};
            return Mode;
        }

        ScreenSize ModeSize(const DEVMODEW& Mode)
        {
            return {Mode.dmPelsWidth, Mode.dmPelsHeight};
        }

        bool SameScreenMode(const DEVMODEW& A, const DEVMODEW& B)
        {
            return ModeSize(A) == ModeSize(B) && A.dmDisplayFrequency == B.dmDisplayFrequency &&
                A.dmDisplayOrientation == B.dmDisplayOrientation;
        }

        bool UsableScreenMode(const DEVMODEW& Mode, const DEVMODEW& Current)
        {
            return Mode.dmBitsPerPel >= 32 && Mode.dmDisplayOrientation == Current.dmDisplayOrientation &&
                !(Mode.dmDisplayFlags & DM_INTERLACED) && Mode.dmPelsWidth >= 640 &&
                Mode.dmPelsHeight >= 480 && Mode.dmPelsWidth <= 16384 && Mode.dmPelsHeight <= 16384;
        }

        bool ChangeScreenMode(const std::wstring& Device, DEVMODEW Mode)
        {
            Mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
            return ChangeDisplaySettingsExW(Device.c_str(), &Mode, nullptr, CDS_TEST, nullptr) ==
                DISP_CHANGE_SUCCESSFUL &&
                ChangeDisplaySettingsExW(Device.c_str(), &Mode, nullptr, 0, nullptr) ==
                DISP_CHANGE_SUCCESSFUL;
        }

        // Windows exposes per-display scaling through private CCD source packets.
        // Treat unrecognized replies and cloned sources as unsupported.
        constexpr std::array<unsigned, 12> ScaleSteps{100, 125, 150, 175, 200, 225, 250, 300, 350, 400, 450,
            500};

        struct ScaleQuery
        {
            DISPLAYCONFIG_DEVICE_INFO_HEADER Header{};
            std::int32_t Min = 0, Current = 0, Max = 0;
        };

        struct ScaleChange
        {
            DISPLAYCONFIG_DEVICE_INFO_HEADER Header{};
            std::int32_t Step = 0;
        };

        static_assert(sizeof(ScaleQuery) == 32 && sizeof(ScaleChange) == 24);

        std::optional<ScaleQuery> ReadDisplayScale(const DisplayInfo& Display)
        {
            const auto Name = ScreenDevice(Display);
            if (Name.empty())
                return {};
            const auto Paths = ActivePaths();
            const auto Match = std::ranges::find_if(Paths,
                [&](const auto& Path) { return SourceName(Path.sourceInfo) == Name; });
            if (Match == Paths.end() ||
                std::ranges::any_of(std::next(Match), Paths.end(),
                    [&](const auto& Path) { return SameSource(Path, *Match); }))
                return {};
            ScaleQuery Query{{static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(-3), sizeof(ScaleQuery),
                Match->sourceInfo.adapterId, Match->sourceInfo.id}};
            if (DisplayConfigGetDeviceInfo(&Query.Header) != ERROR_SUCCESS)
                return {};
            constexpr auto Count = static_cast<int>(ScaleSteps.size());
            if (Query.Min > 0 || Query.Min <= -Count || Query.Max < 0 || Query.Max >= Count ||
                Query.Max - Query.Min >= Count || Query.Current < Query.Min || Query.Current > Query.Max)
                return {};
            return Query;
        }

        bool WriteDisplayScale(const ScaleQuery& Query, unsigned Percent)
        {
            const auto Steps =
                std::span(ScaleSteps).first(static_cast<std::size_t>(Query.Max - Query.Min + 1));
            const auto Value = std::ranges::find(Steps, Percent);
            if (Value == Steps.end())
                return false;
            ScaleChange Change{{static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(-4), sizeof(ScaleChange),
                                   Query.Header.adapterId, Query.Header.id},
                Query.Min + static_cast<std::int32_t>(Value - Steps.begin())};
            return DisplayConfigSetDeviceInfo(&Change.Header) == ERROR_SUCCESS;
        }
    } // namespace

    struct ScreenModeLease::State
    {
        struct Entry
        {
            std::wstring Device;
            DEVMODEW Original, Applied;
        };

        std::map<unsigned, Entry> Entries;

        struct ScaleEntry
        {
            std::wstring Device;
            unsigned Original, Applied;
        };

        std::map<unsigned, ScaleEntry> ScaleEntries;
    };

    ScreenModeLease::ScreenModeLease() : Implementation(std::make_unique<State>())
    {
    }

    ScreenModeLease::~ScreenModeLease()
    {
        while (!Implementation->Entries.empty())
        {
            const auto Id = Implementation->Entries.begin()->first;
            try
            {
                (void)Restore(Id);
            }
            catch (const std::exception&)
            {
            }
            Implementation->Entries.erase(Id);
        }
        try
        {
            if (Implementation->ScaleEntries.empty())
                return;
            const auto Displays = ActiveDisplays();
            for (const auto& [Id, Entry] : Implementation->ScaleEntries)
            {
                const auto Display = std::ranges::find(Displays, Id, &DisplayInfo::Id);
                if (Display == Displays.end() || ScreenDevice(*Display) != Entry.Device)
                    continue;
                if (const auto Query = ReadDisplayScale(*Display);
                    Query && ScaleSteps[Query->Current - Query->Min] == Entry.Applied)
                    (void)WriteDisplayScale(*Query, Entry.Original);
            }
        }
        catch (const std::exception&)
        {
        }
    }

    ScreenModes ScreenModeLease::Modes(const DisplayInfo& Display) const
    {
        if (Display.IsVirtual)
        {
            if (Display.Bounds.Width < 320 || Display.Bounds.Height < 180)
                return {};
            const ScreenSize Current{static_cast<unsigned>(Display.Bounds.Width) & ~1u,
                static_cast<unsigned>(Display.Bounds.Height) & ~1u};
            return ScreenModes{Current, {Current}};
        }
        const auto Device = ScreenDevice(Display);
        const auto Current = ScreenMode(Device, ENUM_CURRENT_SETTINGS);
        if (!Current)
            return {};
        const auto Entry = Implementation->Entries.find(Display.Id);
        ScreenModes Result{
            ModeSize(Entry == Implementation->Entries.end() ? *Current : Entry->second.Original),
            {ModeSize(*Current)}};
        for (DWORD Index = 0; Index < 2048; ++Index)
        {
            const auto Mode = ScreenMode(Device, Index);
            if (!Mode)
                break;
            const auto Size = ModeSize(*Mode);
            if (UsableScreenMode(*Mode, *Current) &&
                std::ranges::find(Result.Sizes, Size) == Result.Sizes.end())
                Result.Sizes.push_back(Size);
        }
        std::ranges::sort(Result.Sizes,
            [](ScreenSize A, ScreenSize B)
            {
                if (A.Width != B.Width)
                    return A.Width > B.Width;
                return A.Height > B.Height;
            });
        if (Result.Sizes.size() > 64)
            Result.Sizes.resize(64);
        return Result;
    }

    std::optional<ScreenScales> ScreenModeLease::Scales(const DisplayInfo& Display) const
    {
        const auto Query = ReadDisplayScale(Display);
        if (!Query)
            return {};
        return ScreenScales{ScaleSteps[Query->Current - Query->Min], ScaleSteps[-Query->Min],
            {ScaleSteps.begin(), ScaleSteps.begin() + (Query->Max - Query->Min + 1)}};
    }

    bool ScreenModeLease::Scale(const DisplayInfo& Display, unsigned Percent)
    {
        const auto Query = ReadDisplayScale(Display);
        if (!Query || !Display.Id)
            return false;
        const auto Current = ScaleSteps[Query->Current - Query->Min];
        if (Current == Percent)
            return true;
        auto& Scales = Implementation->ScaleEntries;
        const auto Entry = Scales.find(Display.Id);
        const auto Original =
            Entry != Scales.end() && Current == Entry->second.Applied ? Entry->second.Original : Current;
        const auto Device = ScreenDevice(Display);
        if (!WriteDisplayScale(*Query, Percent))
            return false;
        // 虚拟显示器在会话结束时会被整块卸载并原子恢复物理主屏，跳过重复的虚拟屏 DPI 回写可避免断连时触发双倍 WM_DPICHANGED。
        if (Display.IsVirtual)
            return true;
        try
        {
            Scales.insert_or_assign(Display.Id, State::ScaleEntry{Device, Original, Percent});
        }
        catch (const std::exception&)
        {
            (void)WriteDisplayScale(*Query, Current);
            throw;
        }
        return true;
    }

    bool ScreenModeLease::Apply(const DisplayInfo& Display, ScreenSize Size)
    {
        if (!Size.Width)
            return Restore(Display.Id);
        if (Display.IsVirtual || !Display.Id)
            return false;
        const auto Device = ScreenDevice(Display);
        const auto Current = ScreenMode(Device, ENUM_CURRENT_SETTINGS);
        if (!Current)
            return false;
        if (ModeSize(*Current) == Size)
            return true;
        std::optional<DEVMODEW> Choice;
        for (DWORD Index = 0; Index < 2048; ++Index)
        {
            const auto Mode = ScreenMode(Device, Index);
            if (!Mode)
                break;
            if (!UsableScreenMode(*Mode, *Current) || ModeSize(*Mode) != Size)
                continue;
            const auto Distance = [Current](const DEVMODEW& Value)
            {
                return std::abs(static_cast<int>(Value.dmDisplayFrequency) -
                    static_cast<int>(Current->dmDisplayFrequency));
            };
            if (!Choice || Distance(*Mode) < Distance(*Choice))
                Choice = *Mode;
        }
        if (!Choice)
            return false;
        auto& Entries = Implementation->Entries;
        const auto Entry = Entries.find(Display.Id);
        const auto Original = Entry != Entries.end() && SameScreenMode(*Current, Entry->second.Applied)
            ? Entry->second.Original
            : *Current;
        if (!ChangeScreenMode(Device, *Choice))
            return false;
        const auto Applied = ScreenMode(Device, ENUM_CURRENT_SETTINGS);
        if (!Applied || ModeSize(*Applied) != Size)
        {
            (void)ChangeScreenMode(Device, *Current);
            return false;
        }
        Entries.insert_or_assign(Display.Id, State::Entry{Device, Original, *Applied});
        return true;
    }

    bool ScreenModeLease::Restore(unsigned Id)
    {
        auto& Entries = Implementation->Entries;
        const auto Entry = Entries.find(Id);
        if (Entry == Entries.end())
            return true;
        const auto& [Device, Original, Applied] = Entry->second;
        const auto Current = ScreenMode(Device, ENUM_CURRENT_SETTINGS);
        const auto Displays = ActiveDisplays();
        const auto Display = std::ranges::find(Displays, Id, &DisplayInfo::Id);
        if (Current && Display != Displays.end() && ScreenDevice(*Display) == Device &&
            SameScreenMode(*Current, Applied) && !ChangeScreenMode(Device, Original))
            return false;
        Entries.erase(Entry);
        return true;
    }

    bool ScreenModeLease::Changed() const
    {
        return !Implementation->Entries.empty() || !Implementation->ScaleEntries.empty();
    }

    struct VirtualDisplay::State
    {
        explicit State(VideoConfig Desired, VirtualDisplayRole DisplayRole)
            : Mode(Desired), Role(DisplayRole)
        {
            Watchdog Watchdog;
            Driver = ReserveVirtualDriver(Watchdog);
            Before = ActiveDisplays();
            AllowVirtualHdr = std::ranges::any_of(Before,
                [](const DisplayInfo& D) { return !D.IsVirtual && D.Hdr; });
            if (!std::ranges::any_of(Before, &DisplayInfo::Primary) ||
                (Role == VirtualDisplayRole::Extend && Before.size() >= MaxSessionDisplays))
                throw std::runtime_error("the desktop cannot accommodate another extension");
            auto Configuration = QueryConfiguration(QDC_ONLY_ACTIVE_PATHS | ExtensionQuery);
            if (!Configuration || Configuration->Paths.empty())
                throw VirtualDisplayError(DisplayStatus::DriverUnavailable);
            BeforeConfiguration = std::move(*Configuration);
            Request = {Mode.MaxWidth, Mode.MaxHeight, Mode.Fps * 1000u, {}, "LanRemote", {}};
            // 固定复用稳定的虚拟显示器 GUID，避免每次连接都生成随机 GUID 导致 Windows 设备管理器堆积无数断开态 SMKD1CE 幽灵显示器并触发 explorer 句柄膨胀。
            static constexpr GUID PrimaryVirtualGuid{
                0x7a3e4c10u, 0x5b21u, 0x4d8eu, {0x9au, 0x14u, 0x1au, 0x2bu, 0x3cu, 0x4du, 0x00u, 0x01u}};
            static constexpr GUID ExtendVirtualGuid{
                0x7a3e4c10u, 0x5b21u, 0x4d8eu, {0x9au, 0x14u, 0x1au, 0x2bu, 0x3cu, 0x4du, 0x00u, 0x02u}};
            Request.Instance = Role == VirtualDisplayRole::PrimaryTakeover ? PrimaryVirtualGuid : ExtendVirtualGuid;
            std::snprintf(Request.Serial, sizeof(Request.Serial), "%s",
                Role == VirtualDisplayRole::PrimaryTakeover ? "LRVDA0001" : "LRVDA0002");
            // 若上次进程异常强杀导致该固定槽位残留，先幂等清理再挂载。
            (void)Ioctl(Driver.get(), RemoveDisplay, &Request.Instance, sizeof(Request.Instance), nullptr, 0);
            bool Added = Ioctl(Driver.get(), AddDisplay, &Request, sizeof(Request), &Target, sizeof(Target));
            if (!Added && ((Mode.MaxWidth & 7u) != 0 || (Mode.MaxHeight & 7u) != 0))
            {
                // EDID/CVT 水平像素通常要求 8 像素对齐（如一加 2772 -> 2776），失败时自动对齐重试
                const unsigned AlignedW = std::max(320u, (Mode.MaxWidth + 4u) & ~7u);
                const unsigned AlignedH = std::max(180u, (Mode.MaxHeight + 4u) & ~7u);
                Request.Width = AlignedW;
                Request.Height = AlignedH;
                Added = Ioctl(Driver.get(), AddDisplay, &Request, sizeof(Request), &Target, sizeof(Target));
                if (Added)
                {
                    Mode.MaxWidth = AlignedW;
                    Mode.MaxHeight = AlignedH;
                }
            }
            if (!Added)
            {
                if (FAILED(CoCreateGuid(&Request.Instance)))
                    throw std::runtime_error("virtual display identity failed");
                std::snprintf(Request.Serial, sizeof(Request.Serial), "%08lX%04X", Request.Instance.Data1,
                    Request.Instance.Data2);
                if (!Ioctl(Driver.get(), AddDisplay, &Request, sizeof(Request), &Target, sizeof(Target)))
                {
                    Remove();
                    throw std::runtime_error("virtual display creation failed");
                }
            }
            try
            {
                Ping = std::jthread(
                    [this, Interval = std::chrono::milliseconds(std::min(Watchdog.Timeout, 5u) * 1000u / 3)](
                        std::stop_token Stop)
                    {
                        std::mutex Mutex;
                        std::unique_lock Lock(Mutex);
                        while (!Stop.stop_requested())
                        {
                            if (!Ioctl(Driver.get(), WatchdogPing, nullptr, 0, nullptr, 0))
                            {
                                Failed = true;
                                break;
                            }
                            Sleep.wait_for(Lock, Stop, Interval, [] { return false; });
                        }
                    });
            }
            catch (...)
            {
                Remove();
                throw;
            }
        }

        ~State()
        {
            Ping.request_stop();
            if (Ping.joinable())
                Ping.join();
            Remove();
        }

        bool Remove()
        {
            if (Removed)
                return true;
            Removed = true;
            if (HdrTargetState)
            {
                // 卸载虚拟屏前先关闭其 HDR，避免 Windows MonitorDataStore 永久记住 HDREnabled=1 导致后续 SDR 会话过曝
                (void)SetVirtualHdr(Target, false);
                HdrTargetState = false;
            }
            if (Role == VirtualDisplayRole::PrimaryTakeover)
            {
                // 先原子恢复保存的实体显示器拓扑，再卸载虚拟屏，保证所有窗口与桌面无损回迁
                //（即使 Windows CCD 记住了固定 GUID 提前自动激活虚拟屏导致 Activated=false，也必须恢复）。
                (void)RestoreSavedConfiguration(BeforeConfiguration);
                const bool DriverRemoved = Ioctl(Driver.get(), RemoveDisplay, &Request.Instance,
                    sizeof(Request.Instance), nullptr, 0);
                const auto Until = Clock::now() + std::chrono::milliseconds(1500);
                while (Clock::now() < Until)
                {
                    const auto Displays = ActiveDisplays();
                    const bool HasPhysical = std::ranges::any_of(Displays,
                        [](const DisplayInfo& Item) { return !Item.IsVirtual && Item.Id != 0; });
                    if (HasPhysical)
                        break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
                if (ActiveDisplays().empty())
                {
                    (void)SetDisplayConfig(0, nullptr, 0, nullptr,
                        SDC_APPLY | SDC_TOPOLOGY_EXTEND | SDC_ALLOW_CHANGES);
                }
                return DriverRemoved;
            }
            return Ioctl(Driver.get(), RemoveDisplay, &Request.Instance, sizeof(Request.Instance), nullptr, 0);
        }

        struct ExtensionSource
        {
            std::wstring Name;
            DisplayInfo Info;
        };

        std::optional<ExtensionSource> FindExtension(std::span<const DISPLAYCONFIG_PATH_INFO> Paths) const
        {
            const auto Path = std::ranges::find_if(Paths,
                [this](const auto& Candidate) { return MatchesTarget(Candidate, Target); });
            if (Path == Paths.end())
                return {};
            auto Name = SourceName(Path->sourceInfo);
            if (Name.empty() ||
                std::ranges::any_of(Paths,
                    [&](const auto& Other)
                    {
                        return &Other != &*Path &&
                            (SameSource(Other, *Path) || SourceName(Other.sourceInfo) == Name);
                    }))
                return {};
            auto Info = ReadMode(MonitorNamed(Name), &Target);
            if (!Info.Id)
                return {};
            if (Role == VirtualDisplayRole::Extend)
            {
                if (Info.Primary ||
                    std::ranges::find(Before, Info.Id, &DisplayInfo::Id) != Before.end())
                    return {};
            }
            else
            {
                if (!Info.Primary)
                    return {};
            }
            Info.IsVirtual = true;
            return ExtensionSource{std::move(Name), Info};
        }

        VideoConfig Mode;
        VirtualDisplayRole Role = VirtualDisplayRole::Extend;
        Handle Driver;
        AddRequest Request{};
        Target Target{};
        std::vector<DisplayInfo> Before;
        DisplayConfiguration BeforeConfiguration;
        std::condition_variable_any Sleep;
        std::jthread Ping;
        std::atomic_bool Failed{false};
        bool Configured = false;
        bool Removed = false;
        bool Activated = false;
        bool AllowVirtualHdr = false;
        bool HdrTargetState = false;
        unsigned AppliedRefresh = 0;
        Clock::time_point NextActivation{};
        Clock::time_point HdrWaitUntil{};
    };

    VirtualDisplay::VirtualDisplay(VideoConfig Mode, VirtualDisplayRole Role)
        : Implementation(std::make_unique<State>(Mode, Role))
    {
    }

    VirtualDisplay::~VirtualDisplay() = default;

    std::optional<DisplayInfo> VirtualDisplay::Ready()
    {
        auto& State = *Implementation;
        if (State.Failed)
            throw std::runtime_error("virtual display driver stopped responding");
        const auto Configuration = QueryConfiguration(QDC_ONLY_ACTIVE_PATHS | ExtensionQuery);
        if (!Configuration)
            return {};
        if (State.Role == VirtualDisplayRole::Extend &&
            !KeepsExistingDisplays(State.BeforeConfiguration, *Configuration, State.Target))
            throw std::runtime_error("existing displays changed while creating the extension");
        const auto Source = State.FindExtension(Configuration->Paths);
        if (!Source)
        {
            if (Clock::now() >= State.NextActivation)
            {
                if (State.Role == VirtualDisplayRole::PrimaryTakeover)
                {
                    if (ActivateExclusivePrimary(State.Target, State.Mode))
                        State.Activated = true;
                }
                else if (!State.Activated)
                {
                    State.Activated = ActivateExtension(State.BeforeConfiguration, State.Target, State.Mode);
                }
                State.NextActivation = Clock::now() + std::chrono::milliseconds(250);
            }
            return {};
        }
        if (!State.Configured)
        {
            if (!MatchesMode(Source->Info, State.Mode, State.AppliedRefresh))
            {
                auto Desired = ReportedMode(Source->Name, State.Mode);
                if (!Desired)
                    return {};
                if (ChangeDisplaySettingsExW(Source->Name.c_str(), &*Desired, nullptr, CDS_TEST, nullptr) !=
                    DISP_CHANGE_SUCCESSFUL)
                    throw std::runtime_error("Windows rejected the virtual display mode");
                const auto Current = State.FindExtension(ActivePaths());
                if (!Current || Current->Name != Source->Name ||
                    Current->Info.Monitor != Source->Info.Monitor)
                    return {};
                if (ChangeDisplaySettingsExW(Source->Name.c_str(), &*Desired, nullptr, 0, nullptr) !=
                    DISP_CHANGE_SUCCESSFUL)
                    throw std::runtime_error("Windows could not apply the virtual display mode");
                State.AppliedRefresh = Desired->dmDisplayFrequency;
            }
            else
            {
                State.AppliedRefresh = Source->Info.Refresh;
            }
            State.Configured = true;
            // 为主屏接管虚拟屏自动匹配合理的 Windows DPI 缩放（避免平板 2880×1800 / 手机 2772×1240 沿用错配缩放导致任务栏比例畸形）
            if (State.Role == VirtualDisplayRole::PrimaryTakeover)
            {
                const unsigned W = static_cast<unsigned>(Source->Info.Bounds.Width);
                const unsigned H = static_cast<unsigned>(Source->Info.Bounds.Height);
                const unsigned PreferredScale =
                    (W >= 2560u && H >= 1600u && H <= 1950u) ? 175u // 平板 2880×1800 (16:10) -> 与 UU 远程默认虚拟屏一致的 175% 清晰比例
                    : (W >= 2100u && H <= 1350u)             ? 175u // 手机 2772×1240 (20:9) -> 适手任务栏与窗口比例
                    : (W >= 3440u)                           ? 150u // 4K / 超宽屏
                    : (W >= 2400u)                           ? 125u // 2K 屏
                                                             : 100u;
                if (const auto Query = ReadDisplayScale(Source->Info))
                {
                    if (!WriteDisplayScale(*Query, PreferredScale) && PreferredScale == 175u)
                        (void)WriteDisplayScale(*Query, 150u);
                }
            }
            const bool WantHdr = State.Mode.Color != VideoColor::Sdr && State.AllowVirtualHdr;
            State.HdrTargetState = WantHdr;
            if (WantHdr && !Source->Info.Hdr)
            {
                if (SetVirtualHdr(State.Target, true))
                    State.HdrWaitUntil = Clock::now() + std::chrono::milliseconds(800);
            }
            else if (!WantHdr && Source->Info.Hdr)
            {
                // 物理屏未开启 HDR 或本次会话请求 SDR 时，强制关闭虚拟屏可能被系统残留记忆的 HDR，杜绝过曝
                if (SetVirtualHdr(State.Target, false))
                    State.HdrWaitUntil = Clock::now() + std::chrono::milliseconds(800);
            }
            return {};
        }
        if ((Source->Info.Hdr != State.HdrTargetState && Clock::now() < State.HdrWaitUntil) ||
            !MatchesMode(Source->Info, State.Mode, State.AppliedRefresh) ||
            (State.Role == VirtualDisplayRole::Extend && ActiveDisplays().size() <= State.Before.size()))
            return {};
        return Source->Info;
    }

    std::optional<DisplayInfo> VirtualDisplay::Active() const
    {
        if (Implementation->Removed || Implementation->Failed)
            return {};
        if (const auto Source = Implementation->FindExtension(ActivePaths()))
            return Source->Info;
        return {};
    }

    DisplayStatus ProbeVirtualDisplay()
    {
        try
        {
            Watchdog Status;
            const auto Driver = ReserveVirtualDriver(Status);
            return DisplayStatus::Available;
        }
        catch (const VirtualDisplayError& Error)
        {
            return Error.Status;
        }
    }

    bool VirtualDisplayAvailable()
    {
        return ProbeVirtualDisplay() == DisplayStatus::Available;
    }

    bool VirtualDisplay::Remove()
    {
        return Implementation->Remove();
    }

    bool VirtualDisplay::IsPresent() const
    {
        const auto Paths = QueryPaths(QDC_ALL_PATHS | QDC_VIRTUAL_MODE_AWARE);
        return !Paths ||
            std::ranges::any_of(*Paths,
                [this](const auto& Path)
                {
                    return (Path.targetInfo.targetAvailable || (Path.flags & DISPLAYCONFIG_PATH_ACTIVE)) &&
                        MatchesTarget(Path, Implementation->Target);
                });
    }

} // namespace lr::windows
