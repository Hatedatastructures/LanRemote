#include <LanRemote/Platform/Windows/Display.hpp>
#include <LanRemote/Platform/Windows/Detail/Display/CcdTopology.hpp>

#include <cfgmgr32.h>
#include <objbase.h>
#include <winioctl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <span>
#include <stdexcept>
#include <thread>
#include <utility>

namespace lr::windows
{
    namespace
    {
        // SudoVDA 0.2 IddCx device interface and request layout.
        constexpr GUID DeviceInterface{0xe5bcc234, 0x1e0c, 0x418a,
            {0xa0, 0xd4, 0xef, 0x8b, 0x75, 0x01, 0x41, 0x4d}};

        constexpr auto ControlCode(unsigned Function) noexcept
            -> DWORD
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
            UINT Width;
            UINT Height;
            UINT RefreshMilliHz;
            GUID Instance;
            char Name[14];
            char Serial[14];
        };

        static_assert(sizeof(AddRequest) == 56);

        struct Watchdog
        {
            UINT Timeout = 0;
            UINT Countdown = 0;
        };

        struct HandleClose
        {
            auto operator()(void* Object) const noexcept
                -> void
            {
                if (Object && Object != INVALID_HANDLE_VALUE)
                {
                    CloseHandle(Object);
                }
            }
        };

        using Handle = std::unique_ptr<void, HandleClose>;

        auto DriverPath()
            -> std::wstring
        {
            auto Guid = DeviceInterface;
            constexpr auto Present = CM_GET_DEVICE_INTERFACE_LIST_PRESENT;
            for (int Attempt = 0; Attempt < 3; ++Attempt)
            {
                ULONG Size = 0;
                if (CM_Get_Device_Interface_List_SizeW(&Size, &Guid, nullptr, Present) != CR_SUCCESS)
                {
                    break;
                }
                if (Size <= 1)
                {
                    throw VirtualDisplayError(DisplayStatus::DriverMissing);
                }
                std::vector<wchar_t> Paths(Size);
                const auto Result =
                    CM_Get_Device_Interface_ListW(&Guid, nullptr, Paths.data(), Size, Present);
                if (Result == CR_BUFFER_SMALL)
                {
                    continue;
                }
                if (Result != CR_SUCCESS)
                {
                    break;
                }
                const std::wstring First = Paths.data();
                if (First.empty())
                {
                    throw VirtualDisplayError(DisplayStatus::DriverMissing);
                }
                // One exclusive handle cannot protect other adapters in the driver's shared watchdog.
                if (First.size() + 1 >= Paths.size() || Paths[First.size() + 1] != L'\0')
                {
                    throw VirtualDisplayError(DisplayStatus::DriverBusy);
                }
                return First;
            }
            throw VirtualDisplayError(DisplayStatus::DriverUnavailable);
        }

        auto RequireUnusedAdapter(const std::wstring& Driver)
            -> void
        {
            const auto Instance = detail::DeviceInstance(Driver.c_str());
            const auto Paths = detail::QueryPaths(QDC_ALL_PATHS | QDC_VIRTUAL_MODE_AWARE);
            if (Instance.empty() || !Paths)
            {
                throw VirtualDisplayError(DisplayStatus::DriverUnavailable);
            }
            bool Unknown = false;
            for (const auto& Path : *Paths)
            {
                if (!Path.targetInfo.targetAvailable && !(Path.flags & DISPLAYCONFIG_PATH_ACTIVE))
                {
                    continue;
                }
                const auto Adapter = detail::DisplayAdapterInstance(Path.targetInfo.adapterId);
                if (Adapter.empty())
                {
                    Unknown = true;
                }
                else if (CompareStringOrdinal(Instance.c_str(), -1, Adapter.c_str(), -1, TRUE) == CSTR_EQUAL)
                {
                    throw VirtualDisplayError(DisplayStatus::DriverBusy);
                }
            }
            if (Unknown)
            {
                throw VirtualDisplayError(DisplayStatus::DriverUnavailable);
            }
        }

        auto Ioctl(HANDLE DeviceHandle, DWORD Code, void* In, DWORD InSize, void* Out, DWORD OutSize)
            -> bool
        {
            Handle Event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            if (!Event)
            {
                return false;
            }
            OVERLAPPED Request{};
            Request.hEvent = Event.get();
            DWORD Received = 0;
            if (!DeviceIoControl(DeviceHandle, Code, In, InSize, Out, OutSize, &Received, &Request))
            {
                if (GetLastError() != ERROR_IO_PENDING)
                {
                    return false;
                }
                if (!GetOverlappedResultEx(DeviceHandle, &Request, &Received, 1200, FALSE))
                {
                    CancelIoEx(DeviceHandle, &Request);
                    if (!GetOverlappedResult(DeviceHandle, &Request, &Received, TRUE))
                    {
                        return false;
                    }
                }
            }
            return Received == OutSize;
        }

        auto CompatibleDriver(HANDLE Driver, Watchdog& Status)
            -> bool
        {
            std::array<std::uint8_t, 4> Version{};
            return Driver &&
                Ioctl(Driver, ProtocolVersion, nullptr, 0, Version.data(),
                    static_cast<DWORD>(Version.size())) &&
                Version[0] == 0 && Version[1] == 2 &&
                Ioctl(Driver, WatchdogStatus, nullptr, 0, &Status, sizeof(Status)) &&
                Status.Timeout > 0;
        }

        auto ReserveVirtualDriver(Watchdog& Status)
            -> Handle
        {
            const auto Path = DriverPath();
            const auto Raw = CreateFileW(Path.c_str(), GENERIC_READ | GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED,
                nullptr);
            if (Raw == INVALID_HANDLE_VALUE)
            {
                const auto Error = GetLastError();
                throw VirtualDisplayError(Error == ERROR_SHARING_VIOLATION || Error == ERROR_BUSY
                        ? DisplayStatus::DriverBusy
                        : DisplayStatus::DriverUnavailable);
            }
            Handle Driver(Raw);
            for (const auto Until = Clock::now() + std::chrono::milliseconds(1500);;)
            {
                try { RequireUnusedAdapter(Path); break; }
                catch (const VirtualDisplayError& Error)
                {
                    if (Error.Status != DisplayStatus::DriverBusy || Clock::now() >= Until) { throw; }
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
            }
            if (!CompatibleDriver(Driver.get(), Status))
            {
                throw VirtualDisplayError(DisplayStatus::DriverIncompatible);
            }
            return Driver;
        }

        // 进程内共享 SudoVDA 句柄与看门狗，顶配支持 1 个主屏接管槽位 (LRVDA0001) + 最多 9 个扩展虚拟屏槽位 (LRVDA0002~0010) 满载 SudoVDA 10 屏上限。
        class SharedVirtualDriver
        {
        public:
            static constexpr std::size_t MaxExtendSlots = 9;
            static constexpr std::size_t TotalSlots = 1 + MaxExtendSlots;

            class Token
            {
            public:
                Token() = default;
                Token(SharedVirtualDriver* OwnerIn, std::size_t SlotIn, HANDLE DeviceIn) noexcept
                    : Owner_(OwnerIn), Slot_(SlotIn), Device_(DeviceIn)
                {
                }
                ~Token()
                {
                    Reset();
                }
                Token(const Token&) = delete;
                Token& operator=(const Token&) = delete;
                Token(Token&& Other) noexcept
                    : Owner_(std::exchange(Other.Owner_, nullptr)), Slot_(Other.Slot_),
                      Device_(std::exchange(Other.Device_, nullptr))
                {
                }
                Token& operator=(Token&& Other) noexcept
                {
                    if (this != &Other)
                    {
                        Reset();
                        Owner_ = std::exchange(Other.Owner_, nullptr);
                        Slot_ = Other.Slot_;
                        Device_ = std::exchange(Other.Device_, nullptr);
                    }
                    return *this;
                }

                auto Reset() noexcept
                    -> void
                {
                    if (Owner_)
                    {
                        Owner_->Release(Slot_);
                        Owner_ = nullptr;
                        Device_ = nullptr;
                    }
                }

                [[nodiscard]] auto Get() const noexcept
                    -> HANDLE
                {
                    return Device_;
                }

                [[nodiscard]] auto Slot() const noexcept
                    -> std::size_t
                {
                    return Slot_;
                }

                [[nodiscard]] auto WatchdogFailed() const noexcept
                    -> bool
                {
                    return Owner_ && Owner_->Failed_.load(std::memory_order_acquire);
                }

            private:
                SharedVirtualDriver* Owner_ = nullptr;
                std::size_t Slot_ = 1;
                HANDLE Device_ = nullptr;
            };

            static auto Instance()
                -> SharedVirtualDriver&
            {
                static SharedVirtualDriver Shared;
                return Shared;
            }

            auto Acquire(VirtualDisplayRole Role)
                -> Token
            {
                std::scoped_lock Lock(Mutex_);
                std::size_t Slot = TotalSlots;
                if (Role == VirtualDisplayRole::PrimaryTakeover)
                {
                    if (!SlotActive_[0])
                    {
                        Slot = 0;
                    }
                }
                else
                {
                    for (std::size_t Index = 1; Index < TotalSlots; ++Index)
                    {
                        if (!SlotActive_[Index])
                        {
                            Slot = Index;
                            break;
                        }
                    }
                }
                if (Slot >= TotalSlots)
                {
                    throw VirtualDisplayError(DisplayStatus::DriverBusy);
                }
                if (ActiveCount_ == 0)
                {
                    Watchdog Status{};
                    auto Opened = ReserveVirtualDriver(Status);
                    Failed_.store(false, std::memory_order_release);
                    Device_ = std::move(Opened);
                    WatchdogThread_ = std::jthread(
                        [this, RawHandle = Device_.get(),
                            Interval = std::chrono::milliseconds(std::min(Status.Timeout, 5u) * 1000u / 3)](
                            std::stop_token Stop)
                        {
                            std::mutex WaitMutex;
                            std::unique_lock WaitLock(WaitMutex);
                            while (!Stop.stop_requested())
                            {
                                if (!Ioctl(RawHandle, WatchdogPing, nullptr, 0, nullptr, 0))
                                {
                                    Failed_.store(true, std::memory_order_release);
                                    break;
                                }
                                Sleep_.wait_for(WaitLock, Stop, Interval, [] { return false; });
                            }
                        });
                }
                SlotActive_[Slot] = true;
                ++ActiveCount_;
                return Token{this, Slot, Device_.get()};
            }

            auto Probe()
                -> DisplayStatus
            {
                std::scoped_lock Lock(Mutex_);
                if (ActiveCount_ > 0 && Device_)
                {
                    if (Failed_.load(std::memory_order_acquire))
                    {
                        return DisplayStatus::DriverUnavailable;
                    }
                    const bool HasFreeExtend = std::any_of(
                        SlotActive_.begin() + 1, SlotActive_.end(), [](bool Active) { return !Active; });
                    return HasFreeExtend ? DisplayStatus::Available : DisplayStatus::DriverBusy;
                }
                try
                {
                    Watchdog Status{};
                    static_cast<void>(ReserveVirtualDriver(Status));
                    return DisplayStatus::Available;
                }
                catch (const VirtualDisplayError& Error)
                {
                    return Error.Status;
                }
            }

        private:
            auto Release(std::size_t Slot) noexcept
                -> void
            {
                std::scoped_lock Lock(Mutex_);
                if (Slot < SlotActive_.size() && SlotActive_[Slot])
                {
                    SlotActive_[Slot] = false;
                    if (ActiveCount_ > 0)
                    {
                        --ActiveCount_;
                    }
                }
                if (ActiveCount_ == 0)
                {
                    if (WatchdogThread_.joinable())
                    {
                        WatchdogThread_.request_stop();
                        Sleep_.notify_all();
                        WatchdogThread_.join();
                    }
                    Device_.reset();
                }
            }

            std::mutex Mutex_;
            Handle Device_;
            std::array<bool, TotalSlots> SlotActive_{};
            std::size_t ActiveCount_ = 0;
            std::condition_variable_any Sleep_;
            std::jthread WatchdogThread_;
            std::atomic_bool Failed_{false};
        };

        auto MatchesMode(const DisplayInfo& Info, const VideoConfig& Mode, unsigned AppliedRefresh = 0)
            -> bool
        {
            const int Dw = std::abs(Info.Bounds.Width - static_cast<int>(Mode.MaxWidth));
            const int Dh = std::abs(Info.Bounds.Height - static_cast<int>(Mode.MaxHeight));
            // 兼容非 8 像素对齐的手机物理分辨率（如一加 2772×1240），允许 SudoVDA EDID 对齐在 <=16px 内
            if (Dw > 16 || Dh > 16)
            {
                return false;
            }
            if (AppliedRefresh &&
                std::abs(static_cast<int>(Info.Refresh) - static_cast<int>(AppliedRefresh)) <= 2)
            {
                return true;
            }
            return std::abs(static_cast<int>(Info.Refresh) - static_cast<int>(Mode.Fps)) <= 2;
        }

        auto ReportedMode(const std::wstring& Name, const VideoConfig& Mode)
            -> std::optional<DEVMODEW>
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
                {
                    break;
                }
                const int Dw = std::abs(static_cast<int>(Value.dmPelsWidth) - static_cast<int>(Mode.MaxWidth));
                const int Dh = std::abs(static_cast<int>(Value.dmPelsHeight) - static_cast<int>(Mode.MaxHeight));
                if (Dw > 16 || Dh > 16)
                {
                    continue;
                }
                const int Freq = static_cast<int>(Value.dmDisplayFrequency);
                const int Dist = std::abs(Freq - static_cast<int>(Mode.Fps));
                const int FreqScore = Freq <= static_cast<int>(Mode.Fps) ? Dist : Dist + 1000;
                Value.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
                if (Dw == 0 && Dh == 0)
                {
                    if (Dist <= 1)
                    {
                        return Value;
                    }
                    if (!ExactBest || FreqScore < ExactScore)
                    {
                        ExactBest = Value;
                        ExactScore = FreqScore;
                    }
                }
                else if (const int Score = (Dw + Dh) * 2000 + FreqScore; !NearBest || Score < NearScore)
                {
                    NearBest = Value;
                    NearScore = Score;
                }
            }
            return ExactBest ? ExactBest : NearBest;
        }
    } // namespace

    struct VirtualDisplay::State
    {
        explicit State(VideoConfig Desired, VirtualDisplayRole DisplayRole)
            : Mode(Desired), Role(DisplayRole)
        {
            Driver = SharedVirtualDriver::Instance().Acquire(Role);
            Before = ActiveDisplays();
            AllowVirtualHdr = std::ranges::any_of(Before,
                [](const DisplayInfo& D) { return !D.IsVirtual && D.Hdr; });
            if (!std::ranges::any_of(Before, &DisplayInfo::Primary) ||
                (Role == VirtualDisplayRole::Extend && Before.size() >= MaxSessionDisplays))
            {
                throw std::runtime_error("the desktop cannot accommodate another extension");
            }
            auto Configuration = detail::QueryConfiguration(QDC_ONLY_ACTIVE_PATHS | detail::ExtensionQuery);
            if (!Configuration || Configuration->Paths.empty())
            {
                throw VirtualDisplayError(DisplayStatus::DriverUnavailable);
            }
            BeforeConfiguration = std::move(*Configuration);
            Request = {Mode.MaxWidth, Mode.MaxHeight, Mode.Fps * 1000u, {}, "LanRemote", {}};
            // 按固定槽位编号 (0=PrimaryTakeover LRVDA0001, 1~9=Extend LRVDA0002~0010) 复用稳定 GUID，
            // 既支持同时创建多块相同/不同分辨率虚拟屏，又杜绝随机 GUID 在设备管理器堆积断开态幽灵显示器。
            const auto SlotNum = static_cast<unsigned char>(Driver.Slot() + 1u);
            Request.Instance = GUID{0x7a3e4c10u, 0x5b21u, 0x4d8eu,
                {0x9au, 0x14u, 0x1au, 0x2bu, 0x3cu, 0x4du, 0x00u, SlotNum}};
            std::snprintf(Request.Serial, sizeof(Request.Serial), "LRVDA%04u",
                static_cast<unsigned>(SlotNum));
            // 若上次进程异常强杀导致该固定槽位残留，先幂等清理再挂载。
            (void)Ioctl(Driver.Get(), RemoveDisplay, &Request.Instance, sizeof(Request.Instance), nullptr, 0);
            bool Added = Ioctl(Driver.Get(), AddDisplay, &Request, sizeof(Request), &Target, sizeof(Target));
            if (!Added && ((Mode.MaxWidth & 7u) != 0 || (Mode.MaxHeight & 7u) != 0))
            {
                // EDID/CVT 水平像素通常要求 8 像素对齐（如一加 2772 -> 2776），失败时自动对齐重试
                const unsigned AlignedW = std::max(320u, (Mode.MaxWidth + 4u) & ~7u);
                const unsigned AlignedH = std::max(180u, (Mode.MaxHeight + 4u) & ~7u);
                Request.Width = AlignedW;
                Request.Height = AlignedH;
                Added = Ioctl(Driver.Get(), AddDisplay, &Request, sizeof(Request), &Target, sizeof(Target));
                if (Added)
                {
                    Mode.MaxWidth = AlignedW;
                    Mode.MaxHeight = AlignedH;
                }
            }
            if (!Added)
            {
                if (FAILED(CoCreateGuid(&Request.Instance)))
                {
                    throw std::runtime_error("virtual display identity failed");
                }
                std::snprintf(Request.Serial, sizeof(Request.Serial), "%08lX%04X", Request.Instance.Data1,
                    Request.Instance.Data2);
                if (!Ioctl(Driver.Get(), AddDisplay, &Request, sizeof(Request), &Target, sizeof(Target)))
                {
                    Remove();
                    throw std::runtime_error("virtual display creation failed");
                }
            }
        }

        ~State()
        {
            Remove();
            Driver.Reset();
        }

        auto Remove()
            -> bool
        {
            if (Removed)
            {
                return true;
            }
            Removed = true;
            if (HdrTargetState)
            {
                // 卸载虚拟屏前先关闭其 HDR，避免 Windows MonitorDataStore 永久记住 HDREnabled=1 导致后续 SDR 会话过曝
                (void)detail::SetVirtualHdr(Target, false);
                HdrTargetState = false;
            }
            if (Role == VirtualDisplayRole::PrimaryTakeover)
            {
                // 先恢复实体显示器拓扑再卸载虚拟屏，保证所有窗口与桌面无损回迁。
                (void)detail::RestoreSavedConfiguration(BeforeConfiguration);
                const bool DriverRemoved = Ioctl(Driver.Get(), RemoveDisplay, &Request.Instance,
                    sizeof(Request.Instance), nullptr, 0);
                for (const auto Until = Clock::now() + std::chrono::milliseconds(1500); Clock::now() < Until;)
                {
                    if (std::ranges::any_of(ActiveDisplays(),
                            [](const DisplayInfo& Item) { return !Item.IsVirtual && Item.Id != 0; }))
                    {
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
                if (ActiveDisplays().empty())
                {
                    (void)SetDisplayConfig(0, nullptr, 0, nullptr,
                        SDC_APPLY | SDC_TOPOLOGY_EXTEND | SDC_ALLOW_CHANGES);
                }
                return DriverRemoved;
            }
            return Ioctl(Driver.Get(), RemoveDisplay, &Request.Instance, sizeof(Request.Instance), nullptr, 0);
        }

        struct ExtensionSource
        {
            std::wstring Name;
            DisplayInfo Info;
        };

        auto FindExtension(std::span<const DISPLAYCONFIG_PATH_INFO> Paths) const
            -> std::optional<ExtensionSource>
        {
            const auto Path = std::ranges::find_if(Paths,
                [this](const auto& Candidate) { return detail::MatchesTarget(Candidate, Target); });
            if (Path == Paths.end())
            {
                return {};
            }
            auto Name = detail::SourceName(Path->sourceInfo);
            if (Name.empty() ||
                std::ranges::any_of(Paths,
                    [&](const auto& Other)
                    {
                        return &Other != &*Path &&
                            (detail::SameSource(Other, *Path) || detail::SourceName(Other.sourceInfo) == Name);
                    }))
            {
                return {};
            }
            auto Info = detail::ReadMode(detail::MonitorNamed(Name), &Target);
            if (!Info.Id)
            {
                return {};
            }
            const bool ExtendInvalid = Role == VirtualDisplayRole::Extend &&
                (Info.Primary || std::ranges::find(Before, Info.Id, &DisplayInfo::Id) != Before.end());
            if (ExtendInvalid || (Role != VirtualDisplayRole::Extend && !Info.Primary))
            {
                return {};
            }
            Info.IsVirtual = true;
            return ExtensionSource{std::move(Name), Info};
        }

        VideoConfig Mode;
        VirtualDisplayRole Role = VirtualDisplayRole::Extend;
        SharedVirtualDriver::Token Driver;
        AddRequest Request{};
        detail::Target Target{};
        std::vector<DisplayInfo> Before;
        detail::DisplayConfiguration BeforeConfiguration;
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
        auto& CurrentState = *Implementation;
        if (CurrentState.Driver.WatchdogFailed())
        {
            throw std::runtime_error("virtual display driver stopped responding");
        }
        const auto Configuration = detail::QueryConfiguration(QDC_ONLY_ACTIVE_PATHS | detail::ExtensionQuery);
        if (!Configuration)
        {
            return {};
        }
        if (CurrentState.Role == VirtualDisplayRole::Extend &&
            !detail::KeepsExistingDisplays(CurrentState.BeforeConfiguration, *Configuration, CurrentState.Target))
        {
            throw std::runtime_error("existing displays changed while creating the extension");
        }
        const auto Source = CurrentState.FindExtension(Configuration->Paths);
        if (!Source)
        {
            if (Clock::now() >= CurrentState.NextActivation)
            {
                if (CurrentState.Role == VirtualDisplayRole::PrimaryTakeover)
                {
                    if (detail::ActivateExclusivePrimary(CurrentState.Target, CurrentState.Mode))
                    {
                        CurrentState.Activated = true;
                    }
                }
                else if (!CurrentState.Activated)
                {
                    CurrentState.Activated = detail::ActivateExtension(
                        CurrentState.BeforeConfiguration, CurrentState.Target, CurrentState.Mode);
                }
                CurrentState.NextActivation = Clock::now() + std::chrono::milliseconds(250);
            }
            return {};
        }
        if (!CurrentState.Configured)
        {
            if (!MatchesMode(Source->Info, CurrentState.Mode, CurrentState.AppliedRefresh))
            {
                auto Desired = ReportedMode(Source->Name, CurrentState.Mode);
                if (!Desired)
                {
                    return {};
                }
                if (ChangeDisplaySettingsExW(Source->Name.c_str(), &*Desired, nullptr, CDS_TEST, nullptr) !=
                    DISP_CHANGE_SUCCESSFUL)
                {
                    throw std::runtime_error("Windows rejected the virtual display mode");
                }
                const auto Current = CurrentState.FindExtension(detail::ActivePaths());
                if (!Current || Current->Name != Source->Name ||
                    Current->Info.Monitor != Source->Info.Monitor)
                {
                    return {};
                }
                if (ChangeDisplaySettingsExW(Source->Name.c_str(), &*Desired, nullptr, 0, nullptr) !=
                    DISP_CHANGE_SUCCESSFUL)
                {
                    throw std::runtime_error("Windows could not apply the virtual display mode");
                }
                CurrentState.AppliedRefresh = Desired->dmDisplayFrequency;
            }
            else
            {
                CurrentState.AppliedRefresh = Source->Info.Refresh;
            }
            CurrentState.Configured = true;
            // 为主屏接管虚拟屏自动匹配合理的 Windows DPI 缩放（避免平板 2880×1800 / 手机 2772×1240 沿用错配缩放导致任务栏比例畸形）
            if (CurrentState.Role == VirtualDisplayRole::PrimaryTakeover)
            {
                const unsigned W = static_cast<unsigned>(Source->Info.Bounds.Width);
                const unsigned H = static_cast<unsigned>(Source->Info.Bounds.Height);
                const unsigned PreferredScale =
                    (W >= 2560u && H >= 1600u && H <= 1950u) ? 175u // 平板 2880×1800 (16:10) -> 与 UU 远程默认虚拟屏一致的 175% 清晰比例
                    : (W >= 2100u && H <= 1350u)             ? 175u // 手机 2772×1240 (20:9) -> 适手任务栏与窗口比例
                    : (W >= 3440u)                           ? 150u // 4K / 超宽屏
                    : (W >= 2400u)                           ? 125u // 2K 屏
                                                             : 100u;
                if (const auto Query = detail::ReadDisplayScale(Source->Info))
                {
                    if (!detail::WriteDisplayScale(*Query, PreferredScale) && PreferredScale == 175u)
                    {
                        (void)detail::WriteDisplayScale(*Query, 150u);
                    }
                }
            }
            const bool WantHdr = CurrentState.Mode.Color != VideoColor::Sdr && CurrentState.AllowVirtualHdr;
            CurrentState.HdrTargetState = WantHdr;
            // 物理屏未开启 HDR 或本次会话请求 SDR 时会强制关闭虚拟屏残留记忆的 HDR，杜绝过曝
            if (WantHdr != Source->Info.Hdr && detail::SetVirtualHdr(CurrentState.Target, WantHdr))
            {
                CurrentState.HdrWaitUntil = Clock::now() + std::chrono::milliseconds(800);
            }
            return {};
        }
        if ((Source->Info.Hdr != CurrentState.HdrTargetState && Clock::now() < CurrentState.HdrWaitUntil) ||
            !MatchesMode(Source->Info, CurrentState.Mode, CurrentState.AppliedRefresh) ||
            (CurrentState.Role == VirtualDisplayRole::Extend && ActiveDisplays().size() <= CurrentState.Before.size()))
        {
            return {};
        }
        return Source->Info;
    }

    std::optional<DisplayInfo> VirtualDisplay::Active() const
    {
        if (Implementation->Removed || Implementation->Driver.WatchdogFailed())
        {
            return {};
        }
        if (const auto Source = Implementation->FindExtension(detail::ActivePaths()))
        {
            return Source->Info;
        }
        return {};
    }

    DisplayStatus ProbeVirtualDisplay()
    {
        return SharedVirtualDriver::Instance().Probe();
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
        const auto Paths = detail::QueryPaths(QDC_ALL_PATHS | QDC_VIRTUAL_MODE_AWARE);
        return !Paths ||
            std::ranges::any_of(*Paths,
                [this](const auto& Path)
                {
                    return (Path.targetInfo.targetAvailable || (Path.flags & DISPLAYCONFIG_PATH_ACTIVE)) &&
                        detail::MatchesTarget(Path, Implementation->Target);
                });
    }
} // namespace lr::windows
