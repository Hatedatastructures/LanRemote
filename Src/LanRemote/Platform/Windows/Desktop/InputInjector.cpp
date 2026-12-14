#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Platform/Windows/Detail/Desktop/InputDetail.hpp>
#include <LanRemote/Platform/Windows/System.hpp>

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <string_view>

namespace lr::windows
{
    namespace
    {
        auto Inject(INPUT InputEvent)
            -> bool
        {
            return SendInput(1, &InputEvent, sizeof(InputEvent)) == 1;
        }

        auto AbsoluteMouseEvent(POINT Position, bool NoCoalesce)
            -> std::optional<INPUT>
        {
            // 1 秒缓存虚拟桌面边界，消除 1000Hz 拖动期间每秒 4000 次 GetSystemMetrics 系统调用开销。
            struct CachedMetrics
            {
                std::atomic<std::int64_t> Stamp{0};
                std::atomic<int> Left{0};
                std::atomic<int> Top{0};
                std::atomic<int> Width{0};
                std::atomic<int> Height{0};
            };
            static CachedMetrics Metrics;
            const auto NowMs = static_cast<std::int64_t>(GetTickCount64());
            int Left = Metrics.Left.load(std::memory_order_relaxed);
            int Top = Metrics.Top.load(std::memory_order_relaxed);
            int Width = Metrics.Width.load(std::memory_order_relaxed);
            int Height = Metrics.Height.load(std::memory_order_relaxed);
            const auto PrevMs = Metrics.Stamp.load(std::memory_order_relaxed);
            if (Width <= 0 || Height <= 0 || NowMs - PrevMs >= 1000 || NowMs < PrevMs)
            {
                Left = GetSystemMetrics(SM_XVIRTUALSCREEN);
                Top = GetSystemMetrics(SM_YVIRTUALSCREEN);
                Width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
                Height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
                Metrics.Left.store(Left, std::memory_order_relaxed);
                Metrics.Top.store(Top, std::memory_order_relaxed);
                Metrics.Width.store(Width, std::memory_order_relaxed);
                Metrics.Height.store(Height, std::memory_order_relaxed);
                Metrics.Stamp.store(NowMs, std::memory_order_relaxed);
            }
            const auto X = std::int64_t{Position.x} - Left;
            const auto Y = std::int64_t{Position.y} - Top;
            if (X < 0 || X >= Width || Y < 0 || Y >= Height)
            {
                return {};
            }
            INPUT Event{};
            Event.type = INPUT_MOUSE;
            Event.mi.dx = static_cast<LONG>((X * 65536 + 32768) / Width);
            Event.mi.dy = static_cast<LONG>((Y * 65536 + 32768) / Height);
            // 仅在点击/释放落点（NoCoalesce=true）附加 MOUSEEVENTF_MOVE_NOCOALESCE 保证拖放像素精确；
            // 连续高频拖动 Move（NoCoalesce=false）允许系统合并中间移动，避免 Explorer/WinUI 同步重绘导致拖动卡顿。
            Event.mi.dwFlags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | MOUSEEVENTF_MOVE |
                (NoCoalesce ? MOUSEEVENTF_MOVE_NOCOALESCE : 0);
            return Event;
        }

        auto ButtonEvent(unsigned Button, bool Down)
            -> INPUT
        {
            constexpr DWORD Presses[]{0, MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_MIDDLEDOWN,
                MOUSEEVENTF_XDOWN, MOUSEEVENTF_XDOWN};
            constexpr DWORD Releases[]{0, MOUSEEVENTF_LEFTUP, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_MIDDLEUP,
                MOUSEEVENTF_XUP, MOUSEEVENTF_XUP};
            INPUT Event{};
            Event.type = INPUT_MOUSE;
            Event.mi.dwFlags = Down ? Presses[Button] : Releases[Button];
            if (Button >= 4)
            {
                Event.mi.mouseData = Button == 4 ? XBUTTON1 : XBUTTON2;
            }
            return Event;
        }

        auto KeyEvent(unsigned Scan, bool Extended, bool Down)
            -> INPUT
        {
            INPUT Event{};
            Event.type = INPUT_KEYBOARD;
            Event.ki.wScan = static_cast<WORD>(Scan);
            Event.ki.dwFlags = KEYEVENTF_SCANCODE | (Down ? 0 : KEYEVENTF_KEYUP) |
                (Extended ? KEYEVENTF_EXTENDEDKEY : 0);
            return Event;
        }

        class ScopedInputDesktop
        {
        public:
            explicit ScopedInputDesktop(InputDesktopScope Scope)
            {
                if (Scope == InputDesktopScope::Default)
                {
                    Available_ = UserDesktopActive();
                    return;
                }
                Input_ = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS);
                if (!Input_)
                {
                    Input_ = OpenInputDesktop(0, FALSE, GENERIC_ALL);
                }
                if (!Input_)
                {
                    return;
                }
                wchar_t Name[32]{};
                if (!GetUserObjectInformationW(Input_, UOI_NAME, Name, sizeof(Name), nullptr))
                {
                    return;
                }
                const std::wstring_view Desktop(Name);
                if (Desktop != L"Default" && Desktop != L"Winlogon")
                {
                    return;
                }
                Previous_ = GetThreadDesktop(GetCurrentThreadId());
                if (!Previous_)
                {
                    return;
                }
                wchar_t PrevName[32]{};
                const bool HasPrevName =
                    GetUserObjectInformationW(Previous_, UOI_NAME, PrevName, sizeof(PrevName), nullptr) !=
                    FALSE;
                if (HasPrevName && std::wstring_view(PrevName) == Desktop)
                {
                    // 当前线程已附着在目标活跃桌面，无需重复调用 SetThreadDesktop，避免 ERROR_BUSY 导致全部输入失效。
                    Available_ = true;
                    Switched_ = false;
                    Winlogon_ = Desktop == L"Winlogon";
                    return;
                }
                Switched_ = SetThreadDesktop(Input_) != FALSE;
                Available_ = Switched_;
                Winlogon_ = Available_ && Desktop == L"Winlogon";
            }

            ~ScopedInputDesktop()
            {
                if (Switched_ && Previous_)
                {
                    SetThreadDesktop(Previous_);
                }
                if (Input_)
                {
                    CloseDesktop(Input_);
                }
            }

            explicit operator bool() const
            {
                return Available_;
            }

            [[nodiscard]] auto Winlogon() const
                -> bool
            {
                return Winlogon_;
            }

        private:
            HDESK Input_ = nullptr;
            HDESK Previous_ = nullptr;
            bool Available_ = false;
            bool Switched_ = false;
            bool Winlogon_ = false;
        };
    } // namespace

    InputInjector::InputInjector(InputDesktopScope Scope)
        : Scope_(Scope)
    {
        // 托管服务模式（AuthorizedConsoleDesktop）需要跨桌面句柄常驻线程，启用独立高优先级 InputWorker；
        // 普通用户模式（Default）保持同步返回精确的 UIPI/Clip/IntegrityBlocked 结果。
        if (Scope_ == InputDesktopScope::AuthorizedConsoleDesktop)
        {
            Worker_ = std::make_unique<InputWorker>(this);
        }
    }

    InputInjector::~InputInjector()
    {
        ReleaseAll();
        if (PenDevice_)
        {
            const auto CleanupPen = [this]
            {
                InputWorker::CleanupPenDevice(*this);
            };
            if (Worker_)
            {
                Worker_->RunOnPointerThread(CleanupPen);
            }
            else
            {
                CleanupPen();
            }
        }
        Worker_.reset();
    }

    auto InputInjector::Apply(Input Event, Rect Screen, bool* IntegrityBlocked)
        -> bool
    {
        if (Worker_)
        {
            if (IntegrityBlocked)
            {
                *IntegrityBlocked = false;
            }
            if (Event.Kind == InputKind::Release)
            {
                bool Result = false;
                Worker_->Run([&] { Result = ApplyOnWorkerThread(Event, Screen); });
                return Result;
            }
            Worker_->Enqueue(Event, Screen);
            return true;
        }
        return ApplyOnCurrentThread(Event, Screen, IntegrityBlocked);
    }

    auto InputInjector::ApplyOnWorkerThread(Input Event, Rect Screen)
        -> bool
    {
        if (Event.Kind == InputKind::Release)
        {
            ReleaseAllOnCurrentThread();
            return Keys.none() && Buttons.none();
        }
        if (Scope_ != InputDesktopScope::AuthorizedConsoleDesktop)
        {
            if (!UserDesktopActive())
            {
                return false;
            }
            UpdateDesktop(false);
            return ApplyEventCore(Event, Screen, false, nullptr);
        }
        // 离散输入（点击/键盘/滚轮/文本及触控/手写笔按下抬起边沿）每次都实时校验活跃输入桌面，
        // 避免 UAC 切入 Winlogon 后旧 Default 桌面 SendInput 静默落空或触控未及时切入安全桌面。
        const bool IsPointerEdge = (Event.Kind == InputKind::Touch || Event.Kind == InputKind::Pen) &&
            (((Event.A >> 12) & 0xFu) != 2u);
        const bool IsDiscrete = Event.Kind == InputKind::Button || Event.Kind == InputKind::Key ||
            Event.Kind == InputKind::Wheel || Event.Kind == InputKind::Text || IsPointerEdge;
        if (!Worker_->EnsureAttachedDesktop(IsDiscrete))
        {
            return false;
        }
        UpdateDesktop(Worker_->AttachedWinlogon);
        if (ApplyEventCore(Event, Screen, Worker_->AttachedWinlogon, nullptr))
        {
            return true;
        }
        // 仅在真实注入失败（排除零位移无操作事件）时刷新一次桌面句柄并重试。
        if (Event.Kind == InputKind::RawRelativeMove && Event.A == 0 && Event.B == 0)
        {
            return false;
        }
        if (Worker_->EnsureAttachedDesktop(true))
        {
            UpdateDesktop(Worker_->AttachedWinlogon);
            return ApplyEventCore(Event, Screen, Worker_->AttachedWinlogon, nullptr);
        }
        return false;
    }

    auto InputInjector::ApplyOnCurrentThread(Input Event, Rect Screen, bool* IntegrityBlocked)
        -> bool
    {
        if (IntegrityBlocked)
        {
            *IntegrityBlocked = false;
        }
        if (Event.Kind == InputKind::Release)
        {
            ReleaseAllOnCurrentThread();
            return Keys.none() && Buttons.none();
        }
        const ScopedInputDesktop Desktop(Scope_);
        if (!Desktop)
        {
            return false;
        }
        UpdateDesktop(Desktop.Winlogon());
        return ApplyEventCore(Event, Screen, Desktop.Winlogon(), IntegrityBlocked);
    }

    auto InputInjector::ApplyEventCore(Input Event, Rect Screen, bool IsWinlogon, bool* IntegrityBlocked)
        -> bool
    {
        switch (Event.Kind)
        {
        case InputKind::Move:
        {
            if (Screen.Width <= 0 || Screen.Height <= 0)
            {
                return false;
            }
            const auto X = Screen.X + (std::int64_t{Event.A} * (Screen.Width - 1) + 32767) / 65535;
            const auto Y = Screen.Y + (std::int64_t{Event.B} * (Screen.Height - 1) + 32767) / 65535;
            Pointer = std::array{static_cast<int>(X), static_cast<int>(Y)};
            const auto Move = AbsoluteMouseEvent({static_cast<LONG>(X), static_cast<LONG>(Y)}, false);
            return Move && Inject(*Move);
        }
        case InputKind::RelativeMove:
        {
            if (Screen.Width <= 0 || Screen.Height <= 0)
            {
                return false;
            }
            POINT Cursor{};
            if (Pointer)
            {
                Cursor = {(*Pointer)[0], (*Pointer)[1]};
            }
            else if (!GetCursorPos(&Cursor))
            {
                return false;
            }
            const auto X = std::clamp(static_cast<int>(Cursor.x) + static_cast<std::int16_t>(Event.A),
                Screen.X, Screen.X + Screen.Width - 1);
            const auto Y = std::clamp(static_cast<int>(Cursor.y) + static_cast<std::int16_t>(Event.B),
                Screen.Y, Screen.Y + Screen.Height - 1);
            const auto Point = Screen.Map(X, Y);
            if (!Point)
            {
                return false;
            }
            return ApplyEventCore({InputKind::Move, (*Point)[0], (*Point)[1]}, Screen, IsWinlogon,
                IntegrityBlocked);
        }
        case InputKind::RawRelativeMove:
        {
            // 游戏沉浸模式直接注入原生相对鼠标增量，并清除缓存绝对坐标防止随后点击触发镜头瞬移。
            Pointer.reset();
        WinlogonTouchMouse_ = false;
        WinlogonPenMouse_ = false;
            const auto Dx = static_cast<std::int16_t>(Event.A);
            const auto Dy = static_cast<std::int16_t>(Event.B);
            if (!Dx && !Dy)
            {
                return false;
            }
            INPUT Move{};
            Move.type = INPUT_MOUSE;
            Move.mi.dx = static_cast<LONG>(Dx);
            Move.mi.dy = static_cast<LONG>(Dy);
            Move.mi.dwFlags = MOUSEEVENTF_MOVE;
            return Inject(Move);
        }
        case InputKind::Button:
        {
            if (!Event.A || Event.A > 5)
            {
                return false;
            }
            const bool Down = Event.B != 0;
            if (!Down && !Buttons.test(Event.A))
            {
                return true;
            }
            POINT Target{};
            if (Pointer)
            {
                Target = {(*Pointer)[0], (*Pointer)[1]};
            }
            else if (Down && !GetCursorPos(&Target))
            {
                return false;
            }
            const bool OnScreen = Screen.Map(Target.x, Target.y).has_value();
            RECT Clip{};
            const bool ClippedOut = GetClipCursor(&Clip) && Clip.right > Clip.left &&
                Clip.bottom > Clip.top && !PtInRect(&Clip, Target);
            if (Down)
            {
                if (!OnScreen || ClippedOut)
                {
                    return false;
                }
                // 授权控制台代理（LocalSystem）免调用 WindowFromPoint，消除点击时跨进程 WM_NCHITTEST 卡顿。
                if (Scope_ != InputDesktopScope::AuthorizedConsoleDesktop)
                {
                    const HWND Hit = WindowFromPoint(Target);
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
                if (Buttons.test(Event.A))
                {
                    if (!Inject(ButtonEvent(Event.A, false)))
                    {
                        return false;
                    }
                    Buttons.reset(Event.A);
                }
            }
            std::optional<INPUT> Move;
            if (Pointer && OnScreen && !ClippedOut)
            {
                Move = AbsoluteMouseEvent(Target, true);
            }
            const auto Button = ButtonEvent(Event.A, Down);
            if (Move)
            {
                // 保证落点坐标与按键边沿原子同序发送，使拖放准确落在最终指针位置。
                INPUT Events[]{*Move, Button};
                const auto Inserted = SendInput(2, Events, sizeof(INPUT));
                if (Inserted != 2 && (Down || !Inject(Button)))
                {
                    return false;
                }
            }
            else if (!Inject(Button))
            {
                return false;
            }
            Buttons.set(Event.A, Down);
            return true;
        }
        case InputKind::Wheel:
        {
            POINT Target{};
            if (Pointer)
            {
                Target = {(*Pointer)[0], (*Pointer)[1]};
            }
            else if (!GetCursorPos(&Target))
            {
                return false;
            }
            if (Scope_ != InputDesktopScope::AuthorizedConsoleDesktop && !IsWinlogon &&
                (detail::SystemPromptWindow(GetForegroundWindow()) ||
                    detail::SystemPromptWindow(WindowFromPoint(Target))))
            {
                return true;
            }
            if (!Screen.Map(Target.x, Target.y))
            {
                return false;
            }
            RECT Clip{};
            if (GetClipCursor(&Clip) && Clip.right > Clip.left && Clip.bottom > Clip.top &&
                !PtInRect(&Clip, Target))
            {
                return false;
            }
            INPUT Wheel{};
            Wheel.type = INPUT_MOUSE;
            Wheel.mi.dwFlags = Event.B ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL;
            Wheel.mi.mouseData = static_cast<DWORD>(static_cast<std::int16_t>(Event.A));
            if (!Pointer)
            {
                return Inject(Wheel);
            }
            const auto Move = AbsoluteMouseEvent(Target, Buttons.any());
            if (!Move)
            {
                return Inject(Wheel);
            }
            INPUT Events[]{*Move, Wheel};
            return SendInput(2, Events, sizeof(INPUT)) == 2;
        }
        case InputKind::Key:
        {
            if (!Event.A || Event.A >= 128)
            {
                return false;
            }
            const bool Extended = (Event.B & 2) != 0;
            const bool Down = (Event.B & 1) != 0;
            const auto Index = Event.A + (Extended ? 128 : 0);
            if (Down ? Scope_ != InputDesktopScope::AuthorizedConsoleDesktop && !IsWinlogon &&
                    detail::SystemPromptWindow(GetForegroundWindow())
                     : !Keys.test(Index))
            {
                return true;
            }
            if (!Inject(KeyEvent(Event.A, Extended, Down)))
            {
                return false;
            }
            Keys.set(Index, Down);
            return true;
        }
        case InputKind::Text:
        {
            if (Scope_ != InputDesktopScope::AuthorizedConsoleDesktop && !IsWinlogon &&
                detail::SystemPromptWindow(GetForegroundWindow()))
            {
                return true;
            }
            INPUT Events[2]{};
            Events[0].type = INPUT_KEYBOARD;
            Events[0].ki.wScan = Event.A;
            Events[0].ki.dwFlags = KEYEVENTF_UNICODE;
            Events[1] = Events[0];
            Events[1].ki.dwFlags |= KEYEVENTF_KEYUP;
            return SendInput(2, Events, sizeof(INPUT)) == 2;
        }
        case InputKind::Touch:
        {
            const unsigned Phase = (Event.A >> 12) & 0xFu;
            const unsigned Slot = (Event.B >> 12) & 0xFu;
            // Windows 禁止用户态 InjectTouchInput 注入 Winlogon 安全桌面（UAC/锁屏）；
            // 在安全桌面下由已附着 Winlogon 的 LocalSystem+UIAccess 工作线程将主指触控无缝转为绝对鼠标点击/拖动。
            if (IsWinlogon || (WinlogonTouchMouse_ && (Phase == 3 || Phase == 4)))
            {
                return Slot != 0 ||
                    ApplyWinlogonPointerAsMouse(
                        Phase, Event.A & 0xFFFu, Event.B & 0xFFFu, Screen, WinlogonTouchMouse_, false);
            }
            if (Worker_)
            {
                bool Ok = false;
                Worker_->RunOnPointerThread(
                    [&] { Ok = InputWorker::InjectTouch(*this, Event, Screen, IsWinlogon, IntegrityBlocked); });
                return Ok;
            }
            return InputWorker::InjectTouch(*this, Event, Screen, IsWinlogon, IntegrityBlocked);
        }
        case InputKind::PenPressure:
        {
            PenPressure_ = std::min<unsigned>(Event.A, 1024u);
            PenTiltX_ = std::clamp(static_cast<int>(Event.B >> 8) - 90, -90, 90);
            PenTiltY_ = std::clamp(static_cast<int>(Event.B & 0xFFu) - 90, -90, 90);
            return true;
        }
        case InputKind::Pen:
        {
            const unsigned Phase = (Event.A >> 12) & 0xFu;
            if (IsWinlogon || (WinlogonPenMouse_ && (Phase == 3 || Phase == 4)))
            {
                return ApplyWinlogonPointerAsMouse(
                    Phase, Event.A & 0xFFFu, Event.B & 0xFFFu, Screen, WinlogonPenMouse_, true);
            }
            if (Worker_)
            {
                bool Ok = false;
                Worker_->RunOnPointerThread(
                    [&] { Ok = InputWorker::InjectPen(*this, Event, Screen, IsWinlogon, IntegrityBlocked); });
                return Ok;
            }
            return InputWorker::InjectPen(*this, Event, Screen, IsWinlogon, IntegrityBlocked);
        }
        case InputKind::Release:
        case InputKind::CaptureCursor:
        case InputKind::DisplayTarget:
        case InputKind::Gamepad:
            break;
        }
        return false;
    }

    auto InputInjector::ApplyWinlogonPointerAsMouse(unsigned Phase, unsigned X12, unsigned Y12, Rect Screen,
        bool& ActiveFlag, bool HoverIsMove)
        -> bool
    {
        if (Phase < 1 || Phase > 4 || Screen.Width <= 0 || Screen.Height <= 0)
        {
            return true;
        }
        const auto Px = static_cast<int>(Screen.X +
            (std::int64_t{X12} * std::max(1, Screen.Width - 1) + 2047) / 4095);
        const auto Py = static_cast<int>(Screen.Y +
            (std::int64_t{Y12} * std::max(1, Screen.Height - 1) + 2047) / 4095);
        Pointer = std::array{Px, Py};
        if (Phase == 1)
        {
            const auto Move = AbsoluteMouseEvent({Px, Py}, true);
            const auto DownBtn = ButtonEvent(1, true);
            bool Ok = false;
            if (Move)
            {
                INPUT Events[]{*Move, DownBtn};
                Ok = SendInput(2, Events, sizeof(INPUT)) == 2;
            }
            else
            {
                Ok = Inject(DownBtn);
            }
            if (Ok)
            {
                Buttons.set(1, true);
                ActiveFlag = true;
            }
            return Ok;
        }
        if (Phase == 2 || (HoverIsMove && Phase == 4))
        {
            if (Phase == 4 && ActiveFlag)
            {
                ActiveFlag = false;
                Buttons.reset(1);
                (void)Inject(ButtonEvent(1, false));
            }
            const auto Move = AbsoluteMouseEvent({Px, Py}, false);
            return Move && Inject(*Move);
        }
        const bool NeedRelease = ActiveFlag || Buttons.test(1);
        ActiveFlag = false;
        if (!NeedRelease)
        {
            return true;
        }
        const auto Move = AbsoluteMouseEvent({Px, Py}, true);
        const auto UpBtn = ButtonEvent(1, false);
        bool Ok = false;
        if (Move)
        {
            INPUT Events[]{*Move, UpBtn};
            Ok = SendInput(2, Events, sizeof(INPUT)) == 2 || Inject(UpBtn);
        }
        else
        {
            Ok = Inject(UpBtn);
        }
        Buttons.reset(1);
        return Ok;
    }

    auto InputInjector::ReleaseAll()
        -> void
    {
        if (Worker_)
        {
            Worker_->Run([this] { ReleaseAllOnCurrentThread(); });
            return;
        }
        ReleaseAllOnCurrentThread();
    }

    auto InputInjector::ReleaseAllOnCurrentThread()
        -> void
    {
        Pointer.reset();
        WinlogonTouchMouse_ = false;
        WinlogonPenMouse_ = false;
        const bool HasTouch =
            std::ranges::any_of(TouchContacts_, [](const auto& Contact) { return Contact.Active; });
        if (Keys.none() && Buttons.none() && !HasTouch && !PenActive_)
        {
            return;
        }
        const bool OnWorkerThread = Worker_ && std::this_thread::get_id() == Worker_->Thread.get_id();
        auto ReleasePointers = [this](bool DesktopOk)
        {
            if (Worker_)
            {
                Worker_->RunOnPointerThread([this, DesktopOk] { InputWorker::ReleasePointerDevices(*this, DesktopOk); });
            }
            else
            {
                InputWorker::ReleasePointerDevices(*this, DesktopOk);
            }
        };
        if (OnWorkerThread)
        {
            // Worker 线程直接复用自身持久化的桌面附着，严禁创建 ScopedInputDesktop 析构回切桌面导致缓存失步。
            if (!Worker_->EnsureAttachedDesktop(true))
            {
                ReleasePointers(false);
                return;
            }
            UpdateDesktop(Worker_->AttachedWinlogon);
            ReleasePointers(true);
        }
        else
        {
            const ScopedInputDesktop Desktop(Scope_);
            if (!Desktop)
            {
                ReleasePointers(false);
                return;
            }
            UpdateDesktop(Desktop.Winlogon());
            ReleasePointers(true);
        }
        for (unsigned Index = 1; Index < Buttons.size(); ++Index)
        {
            if (Buttons.test(Index) && Inject(ButtonEvent(Index, false)))
            {
                Buttons.reset(Index);
            }
        }
        for (unsigned Index = 1; Index < Keys.size(); ++Index)
        {
            if (Keys.test(Index) && Inject(KeyEvent(Index % 128, Index >= 128, false)))
            {
                Keys.reset(Index);
            }
        }
    }

    auto InputInjector::CoveredBySystemPrompt() const
        -> bool
    {
        if (Scope_ == InputDesktopScope::AuthorizedConsoleDesktop)
        {
            return false;
        }
        if (detail::SystemPromptWindow(GetForegroundWindow()))
        {
            return true;
        }
        // 统一使用线程安全的 GetCursorPos，避免与 InputWorker 线程修改 Pointer 产生数据竞争。
        POINT Cursor{};
        return GetCursorPos(&Cursor) && detail::SystemPromptWindow(WindowFromPoint(Cursor));
    }

    auto InputInjector::UpdateDesktop(bool Winlogon)
        -> void
    {
        if (Winlogon_ != Winlogon)
        {
            Keys.reset();
            Buttons.reset();
            Pointer.reset();
        WinlogonTouchMouse_ = false;
        WinlogonPenMouse_ = false;
            Winlogon_ = Winlogon;
        }
    }
} // namespace lr::windows
