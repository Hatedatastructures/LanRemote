#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Platform/Windows/Detail/Desktop/InputDetail.hpp>

#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cwchar>
#include <memory>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>

namespace lr::windows::detail
{
    namespace
    {
        auto InputIntegrity(HANDLE Process, DWORD* UiAccess = nullptr)
            -> std::optional<DWORD>
        {
            HANDLE Token = nullptr;
            if (!OpenProcessToken(Process, TOKEN_QUERY, &Token))
            {
                return {};
            }
            const std::unique_ptr<void, decltype(&CloseHandle)> Guard(Token, CloseHandle);
            DWORD Size = 0;
            if (UiAccess && !GetTokenInformation(Token, TokenUIAccess, UiAccess, sizeof(*UiAccess), &Size))
            {
                return {};
            }
            alignas(TOKEN_MANDATORY_LABEL)
                std::array<BYTE, sizeof(TOKEN_MANDATORY_LABEL) + SECURITY_MAX_SID_SIZE>
                    Data{};
            if (!GetTokenInformation(Token, TokenIntegrityLevel, Data.data(),
                    static_cast<DWORD>(Data.size()), &Size))
            {
                return {};
            }
            const auto Sid = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(Data.data())->Label.Sid;
            if (!IsValidSid(Sid))
            {
                return {};
            }
            const auto Count = *GetSidSubAuthorityCount(Sid);
            if (!Count)
            {
                return {};
            }
            return *GetSidSubAuthority(Sid, Count - 1);
        }
    } // namespace

    auto RequiresHigherIntegrity(HWND Target)
        -> bool
    {
        if (!Target)
        {
            return false;
        }
        static const auto Sender = []() -> std::optional<DWORD>
        {
            DWORD UiAccess = FALSE;
            const auto Integrity = InputIntegrity(GetCurrentProcess(), &UiAccess);
            return UiAccess ? std::nullopt : Integrity;
        }();
        if (!Sender)
        {
            return false;
        }
        DWORD ProcessId = 0;
        GetWindowThreadProcessId(Target, &ProcessId);
        if (!ProcessId || ProcessId == GetCurrentProcessId())
        {
            return false;
        }
        const auto Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ProcessId);
        if (!Process)
        {
            return false;
        }
        const std::unique_ptr<void, decltype(&CloseHandle)> Guard(Process, CloseHandle);
        const auto Receiver = InputIntegrity(Process);
        return Receiver && *Receiver > *Sender;
    }

    auto SystemPromptWindow(HWND Window)
        -> bool
    {
        if (!Window)
        {
            return false;
        }
        wchar_t Name[64]{};
        const int Length = GetClassNameW(Window, Name, static_cast<int>(std::size(Name)));
        const std::wstring_view Class(Name, static_cast<std::size_t>(Length));
        if (Class == L"Shell_SystemDim" || Class == L"Shell_SystemDialog" ||
            Class == L"Shell_SystemDialogProxy")
        {
            return true;
        }
        // 普通桌面上弹出凭据提示框时，同样留给本机操作者处理。
        DWORD ProcessId = 0;
        GetWindowThreadProcessId(Window, &ProcessId);
        const auto Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ProcessId);
        if (!Process)
        {
            return false;
        }
        wchar_t Image[MAX_PATH]{};
        DWORD Size = static_cast<DWORD>(std::size(Image));
        const bool Read = QueryFullProcessImageNameW(Process, 0, Image, &Size) != FALSE;
        CloseHandle(Process);
        if (!Read)
        {
            return false;
        }
        const std::wstring_view Path(Image, Size);
        const auto ImageName = Path.substr(Path.find_last_of(L'\\') + 1);
        return _wcsicmp(ImageName.data(), L"consent.exe") == 0 ||
            _wcsicmp(ImageName.data(), L"CredentialUIBroker.exe") == 0;
    }
} // namespace lr::windows::detail

namespace lr::windows
{
    namespace
    {
        using CreatePenFn = HSYNTHETICPOINTERDEVICE(WINAPI*)(POINTER_INPUT_TYPE, ULONG, POINTER_FEEDBACK_MODE);
        using InjectPenFn = BOOL(WINAPI*)(HSYNTHETICPOINTERDEVICE, const POINTER_TYPE_INFO*, UINT32);
        using DestroyPenFn = VOID(WINAPI*)(HSYNTHETICPOINTERDEVICE);

        auto ResolveCreatePen()
            -> CreatePenFn
        {
            static const auto User32 = GetModuleHandleW(L"user32.dll");
            static const auto Fn = User32
                ? reinterpret_cast<CreatePenFn>(GetProcAddress(User32, "CreateSyntheticPointerDevice"))
                : nullptr;
            return Fn;
        }

        auto ResolveInjectPen()
            -> InjectPenFn
        {
            static const auto User32 = GetModuleHandleW(L"user32.dll");
            static const auto Fn = User32
                ? reinterpret_cast<InjectPenFn>(GetProcAddress(User32, "InjectSyntheticPointerInput"))
                : nullptr;
            return Fn;
        }

        auto ResolveDestroyPen()
            -> DestroyPenFn
        {
            static const auto User32 = GetModuleHandleW(L"user32.dll");
            static const auto Fn = User32
                ? reinterpret_cast<DestroyPenFn>(GetProcAddress(User32, "DestroySyntheticPointerDevice"))
                : nullptr;
            return Fn;
        }

        auto FillTouchContact(POINTER_TOUCH_INFO& Info, unsigned Id, int Cx, int Cy, POINTER_FLAGS Flags,
            int ContactRadius)
            -> void
        {
            Info = {};
            Info.pointerInfo.pointerType = PT_TOUCH;
            Info.pointerInfo.pointerId = Id;
            Info.pointerInfo.ptPixelLocation.x = Cx;
            Info.pointerInfo.ptPixelLocation.y = Cy;
            Info.pointerInfo.pointerFlags = Flags;
            Info.touchFlags = TOUCH_FLAG_NONE;
            Info.touchMask = TOUCH_MASK_CONTACTAREA | TOUCH_MASK_ORIENTATION | TOUCH_MASK_PRESSURE;
            Info.orientation = 90;
            Info.pressure = (Flags & POINTER_FLAG_UP) ? 0u : 512u;
            Info.rcContact.left = Cx - ContactRadius;
            Info.rcContact.right = Cx + ContactRadius;
            Info.rcContact.top = Cy - ContactRadius;
            Info.rcContact.bottom = Cy + ContactRadius;
        }
    } // namespace

    InputInjector::InputWorker::InputWorker(InputInjector* OwnerPtr)
        : Owner(OwnerPtr)
    {
        Thread = std::thread(
            [this]
            {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
                std::unique_lock Lock(Mutex);
                for (;;)
                {
                    Wake.wait(Lock, [this] { return Stop || SyncPending || !Queue.empty(); });
                    if (Stop && Queue.empty() && !SyncPending)
                    {
                        break;
                    }
                    if (SyncPending)
                    {
                        auto Fn = std::move(SyncTask);
                        Lock.unlock();
                        if (Fn)
                        {
                            Fn();
                        }
                        Lock.lock();
                        SyncPending = false;
                        Done.notify_one();
                        continue;
                    }
                    if (!Queue.empty())
                    {
                        const auto Item = Queue.front();
                        Queue.pop_front();
                        Lock.unlock();
                        if (Owner)
                        {
                            (void)Owner->ApplyOnWorkerThread(Item.Event, Item.Screen);
                        }
                        Lock.lock();
                    }
                }
                if (AttachedDesktop)
                {
                    CloseDesktop(AttachedDesktop);
                    AttachedDesktop = nullptr;
                }
            });
    }

    InputInjector::InputWorker::~InputWorker()
    {
        {
            std::scoped_lock Lock(Mutex);
            Stop = true;
        }
        Wake.notify_one();
        if (Thread.joinable())
        {
            Thread.join();
        }
        {
            std::scoped_lock PtrLock(PointerMutex);
            PointerStop = true;
        }
        PointerWake.notify_one();
        if (PointerThread.joinable())
        {
            PointerThread.join();
        }
    }

    auto InputInjector::InputWorker::RunOnPointerThread(std::function<void()> Fn)
        -> void
    {
        std::unique_lock Lock(PointerMutex);
        if (PointerStop)
        {
            return;
        }
        if (!PointerThread.joinable())
        {
            PointerThread = std::thread(
                [this]
                {
                    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
                    std::unique_lock PtrLock(PointerMutex);
                    for (;;)
                    {
                        PointerWake.wait(PtrLock, [this] { return PointerStop || PointerPending; });
                        if (PointerStop && !PointerPending)
                        {
                            break;
                        }
                        auto Task = std::move(PointerTask);
                        PtrLock.unlock();
                        if (Task)
                        {
                            Task();
                        }
                        PtrLock.lock();
                        PointerPending = false;
                        PointerDone.notify_one();
                    }
                });
        }
        PointerTask = std::move(Fn);
        PointerPending = true;
        PointerWake.notify_one();
        PointerDone.wait(Lock, [this] { return !PointerPending; });
    }

    auto InputInjector::InputWorker::EnsureAttachedDesktop(bool ForceRefresh)
        -> bool
    {
        const auto Now = Clock::now();
        // 高频移动事件缓存 100ms 减少系统桌面查询开销，离散点击/按键传入 ForceRefresh=true 立即核对输入桌面，
        // 消除 UAC 弹出后停留在旧 Default 桌面导致 SendInput 静默落空的缺陷。
        if (!ForceRefresh && AttachedDesktop && Now - LastDesktopCheck < std::chrono::milliseconds(100))
        {
            return true;
        }
        LastDesktopCheck = Now;
        HDESK InputDesk = OpenInputDesktop(0, FALSE, GENERIC_ALL);
        if (!InputDesk)
        {
            InputDesk = OpenInputDesktop(
                0, FALSE, DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS | DESKTOP_SWITCHDESKTOP);
        }
        if (!InputDesk)
        {
            return false;
        }
        wchar_t Name[32]{};
        if (!GetUserObjectInformationW(InputDesk, UOI_NAME, Name, sizeof(Name), nullptr))
        {
            CloseDesktop(InputDesk);
            return false;
        }
        const std::wstring_view DeskName(Name);
        if (DeskName != L"Default" && DeskName != L"Winlogon")
        {
            CloseDesktop(InputDesk);
            return false;
        }
        const bool IsWinlogon = DeskName == L"Winlogon";
        HDESK Cur = GetThreadDesktop(GetCurrentThreadId());
        wchar_t CurName[32]{};
        const bool AlreadySame = Cur &&
            GetUserObjectInformationW(Cur, UOI_NAME, CurName, sizeof(CurName), nullptr) != FALSE &&
            std::wstring_view(CurName) == DeskName;
        if (AlreadySame)
        {
            AttachedWinlogon = IsWinlogon;
            if (!AttachedDesktop)
            {
                AttachedDesktop = InputDesk;
            }
            else
            {
                CloseDesktop(InputDesk);
            }
            return true;
        }
        if (!SetThreadDesktop(InputDesk))
        {
            CloseDesktop(InputDesk);
            return false;
        }
        if (AttachedDesktop && AttachedDesktop != InputDesk)
        {
            CloseDesktop(AttachedDesktop);
        }
        AttachedDesktop = InputDesk;
        AttachedWinlogon = IsWinlogon;
        return true;
    }

    auto InputInjector::InputWorker::Enqueue(Input Event, Rect Screen)
        -> void
    {
        {
            std::scoped_lock Lock(Mutex);
            if (Stop)
            {
                return;
            }
            // 连续高频绝对移动与游戏相对移动自动合并，消除点击/高刷拖动与 FPS 视角旋转的排队延迟。
            if (Event.Kind == InputKind::Move && !Queue.empty() &&
                Queue.back().Event.Kind == InputKind::Move)
            {
                Queue.back() = {Event, Screen};
            }
            else if (Event.Kind == InputKind::RawRelativeMove && !Queue.empty() &&
                Queue.back().Event.Kind == InputKind::RawRelativeMove)
            {
                const int SumX = std::clamp(
                    static_cast<int>(static_cast<std::int16_t>(Queue.back().Event.A)) +
                        static_cast<int>(static_cast<std::int16_t>(Event.A)),
                    -32767, 32767);
                const int SumY = std::clamp(
                    static_cast<int>(static_cast<std::int16_t>(Queue.back().Event.B)) +
                        static_cast<int>(static_cast<std::int16_t>(Event.B)),
                    -32767, 32767);
                Queue.back().Event.A = static_cast<std::uint16_t>(static_cast<std::int16_t>(SumX));
                Queue.back().Event.B = static_cast<std::uint16_t>(static_cast<std::int16_t>(SumY));
            }
            else
            {
                if (Queue.size() >= 512)
                {
                    // 满队保护仅淘汰最旧的可合并移动事件，绝不丢弃 Button/Key/Release 离散状态边沿。
                    const auto MotionIt = std::find_if(Queue.begin(), Queue.end(),
                        [](const QueuedInput& Item)
                        {
                            return Item.Event.Kind == InputKind::Move ||
                                Item.Event.Kind == InputKind::RelativeMove ||
                                Item.Event.Kind == InputKind::RawRelativeMove;
                        });
                    if (MotionIt != Queue.end())
                    {
                        Queue.erase(MotionIt);
                    }
                }
                Queue.push_back({Event, Screen});
            }
        }
        Wake.notify_one();
    }

    auto InputInjector::InputWorker::Run(std::function<void()> Fn)
        -> void
    {
        std::unique_lock Lock(Mutex);
        SyncTask = std::move(Fn);
        SyncPending = true;
        Wake.notify_one();
        Done.wait(Lock, [this] { return !SyncPending; });
    }

    auto InputInjector::InputWorker::InjectTouch(InputInjector& Self, Input Event, Rect Screen,
        bool IsWinlogon, bool* IntegrityBlocked)
        -> bool
    {
        const unsigned Phase = (Event.A >> 12) & 0xFu;
        const unsigned Slot = (Event.B >> 12) & 0xFu;
        const unsigned X12 = Event.A & 0xFFFu;
        const unsigned Y12 = Event.B & 0xFFFu;
        if (Phase < 1 || Phase > 4 || Slot >= Self.TouchContacts_.size() || Screen.Width <= 0 ||
            Screen.Height <= 0)
        {
            return false;
        }
        const auto ResetTouchDevice = [&Self]() -> bool
        {
            for (auto& Contact : Self.TouchContacts_)
            {
                Contact.Active = false;
            }
            Self.TouchInitialized_ = InitializeTouchInjection(
                static_cast<UINT32>(Self.TouchContacts_.size()), TOUCH_FEEDBACK_DEFAULT) != FALSE;
            return Self.TouchInitialized_;
        };
        if (!Self.TouchInitialized_ && !ResetTouchDevice())
        {
            return false;
        }
        const auto Px = static_cast<int>(Screen.X +
            (std::int64_t{X12} * std::max(1, Screen.Width - 1) + 2047) / 4095);
        const auto Py = static_cast<int>(Screen.Y +
            (std::int64_t{Y12} * std::max(1, Screen.Height - 1) + 2047) / 4095);
        if (Phase == 1 && Self.Scope_ != InputDesktopScope::AuthorizedConsoleDesktop)
        {
            const HWND Hit = WindowFromPoint({Px, Py});
            if (!IsWinlogon && detail::SystemPromptWindow(Hit))
            {
                return true;
            }
            if (detail::RequiresHigherIntegrity(Hit))
            {
                if (IntegrityBlocked)
                {
                    *IntegrityBlocked = true;
                }
                return false;
            }
        }

        // 按屏幕物理分辨率自适应触点接触半径（2.8K/2K 约 12px），避免 4px 过小导致滑动识别迟钝。
        const int ContactRadius = std::clamp(Screen.Width / 240, 6, 16);
        std::array<POINTER_TOUCH_INFO, 10> Batch{};
        UINT32 Count = 0;
        const auto AppendAllActive = [&](POINTER_FLAGS TargetFlags)
        {
            constexpr POINTER_FLAGS UpdateFlags =
                POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
            for (unsigned Index = 0; Index < Self.TouchContacts_.size(); ++Index)
            {
                if (!Self.TouchContacts_[Index].Active)
                {
                    continue;
                }
                const POINTER_FLAGS Flags = Index == Slot ? TargetFlags : UpdateFlags;
                FillTouchContact(Batch[Count++], Index, Self.TouchContacts_[Index].X,
                    Self.TouchContacts_[Index].Y, Flags, ContactRadius);
            }
        };

        constexpr POINTER_FLAGS DownFlags =
            POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
        constexpr POINTER_FLAGS MoveFlags =
            POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
        auto& Target = Self.TouchContacts_[Slot];
        if (Phase == 1)
        {
            // 若同槽位残留旧触点，先按 UPDATE 过渡避免 Windows 拒绝重复 DOWN。
            const bool AlreadyActive = Target.Active;
            Target = {true, Px, Py};
            AppendAllActive(AlreadyActive ? MoveFlags : DownFlags);
        }
        else if (Phase == 2)
        {
            const bool WasActive = Target.Active;
            Target = {true, Px, Py};
            AppendAllActive(WasActive ? MoveFlags : DownFlags);
        }
        else if (Phase == 4)
        {
            // Windows 11 InjectTouchInput 严禁传入 POINTER_FLAG_CANCELED（必返 ERROR_INVALID_PARAMETER=87
            // 且导致内核触点永久卡死）。无其他活跃触点时直接重置注入器；有其他手指时在原坐标用 UP 抬起该槽位。
            if (!Target.Active)
            {
                return true;
            }
            bool OthersActive = false;
            for (unsigned Index = 0; Index < Self.TouchContacts_.size(); ++Index)
            {
                if (Index != Slot && Self.TouchContacts_[Index].Active)
                {
                    OthersActive = true;
                    break;
                }
            }
            if (!OthersActive)
            {
                return ResetTouchDevice();
            }
            AppendAllActive(POINTER_FLAG_UP);
            Target.Active = false;
        }
        else
        {
            // Phase == 3（正常抬起）。
            if (!Target.Active)
            {
                return true;
            }
            Target.X = Px;
            Target.Y = Py;
            AppendAllActive(POINTER_FLAG_UP);
            Target.Active = false;
        }
        if (!Count)
        {
            return true;
        }
        if (!InjectTouchInput(Count, Batch.data()))
        {
            // 内核超时（ERROR_TIMEOUT=1460）、桌面切换或状态失步时立即重建触控注入设备；
            // 若是新按下帧（Phase 1）则立刻重试一次，保证点击永不卡死。
            if (ResetTouchDevice() && Phase == 1)
            {
                Count = 0;
                Self.TouchContacts_[Slot] = {true, Px, Py};
                FillTouchContact(Batch[Count++], Slot, Px, Py, DownFlags, ContactRadius);
                if (InjectTouchInput(Count, Batch.data()))
                {
                    return true;
                }
                Self.TouchContacts_[Slot].Active = false;
            }
            return false;
        }
        return true;
    }

    auto InputInjector::InputWorker::InjectPen(InputInjector& Self, Input Event, Rect Screen, bool IsWinlogon,
        bool* IntegrityBlocked)
        -> bool
    {
        const unsigned Phase = (Event.A >> 12) & 0xFu;
        const unsigned FlagsBits = (Event.B >> 12) & 0xFu;
        const unsigned X12 = Event.A & 0xFFFu;
        const unsigned Y12 = Event.B & 0xFFFu;
        if (Phase < 1 || Phase > 4 || Screen.Width <= 0 || Screen.Height <= 0)
        {
            return false;
        }
        const auto CreatePen = ResolveCreatePen();
        const auto InjectPenFnPtr = ResolveInjectPen();
        if (!CreatePen || !InjectPenFnPtr)
        {
            return false;
        }
        if (!Self.PenDevice_)
        {
            Self.PenDevice_ = CreatePen(PT_PEN, 1, POINTER_FEEDBACK_DEFAULT);
            if (!Self.PenDevice_)
            {
                return false;
            }
        }
        const auto Px = static_cast<int>(Screen.X +
            (std::int64_t{X12} * std::max(1, Screen.Width - 1) + 2047) / 4095);
        const auto Py = static_cast<int>(Screen.Y +
            (std::int64_t{Y12} * std::max(1, Screen.Height - 1) + 2047) / 4095);
        Self.PenLastX_ = Px;
        Self.PenLastY_ = Py;
        if (Phase == 1 && Self.Scope_ != InputDesktopScope::AuthorizedConsoleDesktop)
        {
            const HWND Hit = WindowFromPoint({Px, Py});
            if (!IsWinlogon && detail::SystemPromptWindow(Hit))
            {
                return true;
            }
            if (detail::RequiresHigherIntegrity(Hit))
            {
                if (IntegrityBlocked)
                {
                    *IntegrityBlocked = true;
                }
                return false;
            }
        }
        POINTER_TYPE_INFO Info{};
        Info.type = PT_PEN;
        Info.penInfo.pointerInfo.pointerType = PT_PEN;
        Info.penInfo.pointerInfo.pointerId = 0;
        Info.penInfo.pointerInfo.ptPixelLocation.x = Px;
        Info.penInfo.pointerInfo.ptPixelLocation.y = Py;
        if (Phase == 1 || Phase == 2)
        {
            Info.penInfo.pointerInfo.pointerFlags =
                (Self.PenActive_ ? POINTER_FLAG_UPDATE : POINTER_FLAG_DOWN) | POINTER_FLAG_INRANGE |
                POINTER_FLAG_INCONTACT;
            Self.PenActive_ = true;
        }
        else if (Phase == 3)
        {
            Info.penInfo.pointerInfo.pointerFlags = POINTER_FLAG_UP | POINTER_FLAG_INRANGE;
            Self.PenActive_ = false;
        }
        else
        {
            Info.penInfo.pointerInfo.pointerFlags = POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE;
            Self.PenActive_ = false;
        }
        Info.penInfo.penFlags = PEN_FLAG_NONE;
        if ((FlagsBits & 1u) != 0)
        {
            Info.penInfo.penFlags |= PEN_FLAG_BARREL;
        }
        if ((FlagsBits & 2u) != 0)
        {
            Info.penInfo.penFlags |= PEN_FLAG_ERASER;
        }
        Info.penInfo.penMask = PEN_MASK_PRESSURE | PEN_MASK_TILT_X | PEN_MASK_TILT_Y;
        Info.penInfo.pressure = (Phase == 3 || Phase == 4) ? 0u : std::clamp(Self.PenPressure_, 1u, 1024u);
        Info.penInfo.tiltX = Self.PenTiltX_;
        Info.penInfo.tiltY = Self.PenTiltY_;
        return InjectPenFnPtr(static_cast<HSYNTHETICPOINTERDEVICE>(Self.PenDevice_), &Info, 1) != FALSE;
    }

    auto InputInjector::InputWorker::ReleasePointerDevices(InputInjector& Self, bool DesktopAvailable)
        -> void
    {
        const bool HasTouch =
            std::ranges::any_of(Self.TouchContacts_, [](const auto& Contact) { return Contact.Active; });
        if (!DesktopAvailable)
        {
            for (auto& Contact : Self.TouchContacts_)
            {
                Contact.Active = false;
            }
            Self.TouchInitialized_ = false;
            Self.PenActive_ = false;
            return;
        }
        if (Self.PenActive_ && Self.PenDevice_)
        {
            if (const auto InjectPenFnPtr = ResolveInjectPen())
            {
                POINTER_TYPE_INFO Up{};
                Up.type = PT_PEN;
                Up.penInfo.pointerInfo.pointerType = PT_PEN;
                Up.penInfo.pointerInfo.pointerId = 0;
                Up.penInfo.pointerInfo.ptPixelLocation.x = Self.PenLastX_;
                Up.penInfo.pointerInfo.ptPixelLocation.y = Self.PenLastY_;
                Up.penInfo.pointerInfo.pointerFlags = POINTER_FLAG_UP;
                InjectPenFnPtr(static_cast<HSYNTHETICPOINTERDEVICE>(Self.PenDevice_), &Up, 1);
            }
            Self.PenActive_ = false;
        }
        if (HasTouch)
        {
            for (auto& Contact : Self.TouchContacts_)
            {
                Contact.Active = false;
            }
            // 通过重调 InitializeTouchInjection 静默清空内核残留触点（不触发误点击，亦不触发 ERROR 87）。
            Self.TouchInitialized_ = InitializeTouchInjection(
                static_cast<UINT32>(Self.TouchContacts_.size()), TOUCH_FEEDBACK_DEFAULT) != FALSE;
        }
    }

    auto InputInjector::InputWorker::CleanupPenDevice(InputInjector& Self)
        -> void
    {
        if (const auto DestroyPen = ResolveDestroyPen(); DestroyPen && Self.PenDevice_)
        {
            DestroyPen(static_cast<HSYNTHETICPOINTERDEVICE>(Self.PenDevice_));
        }
        Self.PenDevice_ = nullptr;
    }
} // namespace lr::windows
