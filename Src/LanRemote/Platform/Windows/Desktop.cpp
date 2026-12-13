#include <LanRemote/Platform/Windows/Desktop.hpp>
#include "SessionPerformancePanel.hpp"
#include "SessionStyle.hpp"
#include <LanRemote/Platform/Windows/Display.hpp>
#include <LanRemote/Platform/Windows/System.hpp>
#include <LanRemote/Media/Endpoint.hpp>

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <imm.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <map>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <numeric>
#include <thread>
#include <utility>

namespace lr::windows
{
    namespace
    {

        bool Inject(INPUT Input)
        {
            return SendInput(1, &Input, sizeof(Input)) == 1;
        }

        std::optional<DWORD> InputIntegrity(HANDLE Process, DWORD* UiAccess = nullptr)
        {
            HANDLE Token = nullptr;
            if (!OpenProcessToken(Process, TOKEN_QUERY, &Token))
                return {};
            const std::unique_ptr<void, decltype(&CloseHandle)> Guard(Token, CloseHandle);
            DWORD Size = 0;
            if (UiAccess && !GetTokenInformation(Token, TokenUIAccess, UiAccess, sizeof(*UiAccess), &Size))
                return {};
            alignas(TOKEN_MANDATORY_LABEL)
                std::array<BYTE, sizeof(TOKEN_MANDATORY_LABEL) + SECURITY_MAX_SID_SIZE>
                    Data{};
            if (!GetTokenInformation(Token, TokenIntegrityLevel, Data.data(), static_cast<DWORD>(Data.size()),
                    &Size))
                return {};
            const auto Sid = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(Data.data())->Label.Sid;
            if (!IsValidSid(Sid))
                return {};
            const auto Count = *GetSidSubAuthorityCount(Sid);
            if (!Count)
                return {};
            return *GetSidSubAuthority(Sid, Count - 1);
        }

        bool RequiresHigherIntegrity(HWND Target)
        {
            if (!Target)
                return false;
            static const auto Sender = []() -> std::optional<DWORD>
            {
                DWORD UiAccess = FALSE;
                const auto Integrity = InputIntegrity(GetCurrentProcess(), &UiAccess);
                return UiAccess ? std::nullopt : Integrity;
            }();
            if (!Sender)
                return false;
            DWORD ProcessId = 0;
            GetWindowThreadProcessId(Target, &ProcessId);
            if (!ProcessId || ProcessId == GetCurrentProcessId())
                return false;
            const auto Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ProcessId);
            if (!Process)
                return false;
            const std::unique_ptr<void, decltype(&CloseHandle)> Guard(Process, CloseHandle);
            const auto Receiver = InputIntegrity(Process);
            return Receiver && *Receiver > *Sender;
        }

        std::optional<INPUT> AbsoluteMouseEvent(POINT Position, bool NoCoalesce)
        {
            // 1 秒缓存虚拟桌面边界，消除 1000Hz 拖动期间每秒 4000 次 GetSystemMetrics 系统调用开销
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
                return {};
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

        INPUT ButtonEvent(unsigned Button, bool Down)
        {
            constexpr DWORD Presses[]{0, MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_MIDDLEDOWN,
                MOUSEEVENTF_XDOWN, MOUSEEVENTF_XDOWN};
            constexpr DWORD Releases[]{0, MOUSEEVENTF_LEFTUP, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_MIDDLEUP,
                MOUSEEVENTF_XUP, MOUSEEVENTF_XUP};
            INPUT Event{};
            Event.type = INPUT_MOUSE;
            Event.mi.dwFlags = Down ? Presses[Button] : Releases[Button];
            if (Button >= 4)
                Event.mi.mouseData = Button == 4 ? XBUTTON1 : XBUTTON2;
            return Event;
        }

        INPUT KeyEvent(unsigned Scan, bool Extended, bool Down)
        {
            INPUT Event{};
            Event.type = INPUT_KEYBOARD;
            Event.ki.wScan = static_cast<WORD>(Scan);
            Event.ki.dwFlags =
                KEYEVENTF_SCANCODE | (Down ? 0 : KEYEVENTF_KEYUP) | (Extended ? KEYEVENTF_EXTENDEDKEY : 0);
            return Event;
        }

        constexpr wchar_t SessionClass[] = L"LanRemote.Session";
        constexpr wchar_t ScreenClass[] = L"LanRemote.Video";
        constexpr wchar_t RendererClass[] = L"LanRemote.VideoRenderer";
        constexpr wchar_t PanelClass[] = L"LanRemote.SessionPanel";
        constexpr wchar_t ModeScrollClass[] = L"LanRemote.ModeScroll";
        constexpr unsigned FullscreenId = 100, QualityId = 101, DetailsId = 102, SessionMenuId = 103,
                           DisconnectId = 105, StatusId = 108, ReportId = 109, RetryId = 110, NoticeId = 111;
        constexpr unsigned ChartId = 112, ReportModeId = 113, PanelId = 115, ToolsId = 117, DisplayId = 118,
                           AudioId = 119, ClipboardId = 120, FilesId = 121, DisplayListId = 123,
                           DisplayApplyId = 124, ClipboardSendId = 125, ClipboardReadId = 126,
                           ClipboardSyncId = 127, PanelBackId = 128, ChoiceNoteId = 130, FirstQualityId = 131;
        constexpr unsigned TouchId = 135, TouchDirectId = 136, TouchpadId = 137;
        constexpr unsigned CaptionMinId = 139, CaptionMaxId = 140, CaptionCloseId = 141;
        constexpr unsigned QualityOptionsId = 145, DisplayOptionsId = 146, SubmenuTitleId = 147;
        constexpr unsigned WindowId = 148, SecurityId = 149, PeripheralsId = 150, MuteId = 151, FitId = 152,
                           MaximizeId = 153, ViewOnlyId = 154, DetachId = 155, RateTitleId = 156,
                           BitrateTitleId = 157, FirstRateId = 158, FirstBitrateId = 166,
                           BitrateSliderId = 169;
        constexpr std::array<unsigned, 8> FrameRates{30, 60, 90, 120, 144, 165, 180, 240};
        constexpr std::array<unsigned, 3> Bitrates{50000, 200000, 500000};
        constexpr unsigned LastQualityId = FirstBitrateId + static_cast<unsigned>(Bitrates.size()) - 1;
        constexpr unsigned FollowRateId = 171, SourceSizeId = 174, LocalSizeId = 175, ModeListId = 176,
                           ScreenSizesId = 177;
        constexpr unsigned ScaleTitleId = 179, FirstScaleId = 180;
        constexpr unsigned PrivacyBlankId = 188, ScreenshotId = 189, RecordId = 190, TrueColorId = 191,
                           VoiceMicId = 192;
        constexpr std::array<unsigned, 5> ScreenScaleSteps{100, 125, 150, 175, 200};
        constexpr unsigned TransitionStillId = 200, MetricsId = 205, FirstTabId = 220,
                           NewDisplayId = FirstTabId + MaxSessionDisplays;
        constexpr std::array<LRESULT, 3> CaptionHits{HTMINBUTTON, HTMAXBUTTON, HTCLOSE};
        constexpr UINT FlushMouseMessage = WM_APP + 1;
        constexpr UINT OpenSessionOptionsMessage = WM_APP + 2;
        constexpr UINT_PTR FullscreenDockTimer = 1;
        constexpr UINT_PTR SubmenuHoverTimer = 2, CaptionTimer = 3, LeafHoverTimer = 4, MoveFlushTimer = 5;
        // 与 UU 远程一致的轻薄紧凑顶栏高度（34 dip）
        constexpr int CaptionHeight = 34, CaptionInset = 10, MenuWidth = 104, MenuHeight = 24;
        constexpr int MenuTop = (CaptionHeight - MenuHeight) / 2;
        constexpr int CaptionButtonWidth = 42;
        enum class PanelPage
        {
            Menu,
            Displays,
            ScreenSizes,
            Presets,
            Window,
            Audio,
            Security,
            Peripherals,
            Tools,
            Connection,
            Clipboard,
            Touch
        };
        constexpr std::array MenuActions{DisplayId, QualityId, WindowId, AudioId, SecurityId, PeripheralsId,
            ToolsId, FullscreenId, DisconnectId};

        constexpr PanelPage MenuPage(unsigned Id)
        {
            switch (Id)
            {
            case DisplayId:
                return PanelPage::Displays;
            case QualityId:
                return PanelPage::Presets;
            case WindowId:
                return PanelPage::Window;
            case AudioId:
                return PanelPage::Audio;
            case SecurityId:
                return PanelPage::Security;
            case PeripheralsId:
                return PanelPage::Peripherals;
            case ToolsId:
                return PanelPage::Tools;
            default:
                return PanelPage::Menu;
            }
        }

        constexpr unsigned MenuAction(PanelPage Page)
        {
            switch (Page)
            {
            case PanelPage::Displays:
            case PanelPage::ScreenSizes:
                return DisplayId;
            case PanelPage::Presets:
                return QualityId;
            case PanelPage::Window:
                return WindowId;
            case PanelPage::Audio:
                return AudioId;
            case PanelPage::Security:
                return SecurityId;
            case PanelPage::Peripherals:
            case PanelPage::Touch:
                return PeripheralsId;
            case PanelPage::Tools:
            case PanelPage::Clipboard:
            case PanelPage::Connection:
                return ToolsId;
            default:
                return 0;
            }
        }

        constexpr PanelPage LeafMenuPage(unsigned Id)
        {
            switch (Id)
            {
            case ScreenSizesId:
                return PanelPage::ScreenSizes;
            case TouchId:
                return PanelPage::Touch;
            case ClipboardId:
                return PanelPage::Clipboard;
            default:
                return PanelPage::Menu;
            }
        }

        constexpr unsigned LeafAction(PanelPage Leaf)
        {
            switch (Leaf)
            {
            case PanelPage::ScreenSizes:
                return ScreenSizesId;
            case PanelPage::Touch:
                return TouchId;
            case PanelPage::Clipboard:
                return ClipboardId;
            default:
                return 0;
            }
        }

        bool AimingAtSubmenu(POINT Origin, POINT Pointer, const RECT& Menu, int Margin)
        {
            // 双向防误触安全三角：支持子菜单在右侧或左侧展开，鼠标朝子菜单近边斜移时延迟切换。
            const bool TargetRight = Menu.left >= Origin.x;
            const bool TargetLeft = Menu.right <= Origin.x;
            if (!TargetRight && !TargetLeft)
                return false;
            const auto Width = TargetRight
                ? (std::int64_t{Menu.left} - Origin.x)
                : (std::int64_t{Origin.x} - Menu.right);
            const auto Advance = TargetRight
                ? (std::int64_t{Pointer.x} - Origin.x)
                : (std::int64_t{Origin.x} - Pointer.x);
            if (Width <= 0 || Advance <= 0 || Advance > Width)
                return false;
            const auto Y = (std::int64_t{Pointer.y} - Origin.y) * Width;
            return Y >= (std::int64_t{Menu.top} - Margin - Origin.y) * Advance &&
                Y <= (std::int64_t{Menu.bottom} + Margin - Origin.y) * Advance;
        }

        bool SystemPromptWindow(HWND Window)
        {
            if (!Window)
                return false;
            wchar_t Name[64]{};
            const int Length = GetClassNameW(Window, Name, static_cast<int>(std::size(Name)));
            const std::wstring_view Class(Name, static_cast<std::size_t>(Length));
            if (Class == L"Shell_SystemDim" || Class == L"Shell_SystemDialog" ||
                Class == L"Shell_SystemDialogProxy")
                return true;
            // Also leave credential prompts to the person at the computer when Windows shows them on the normal desktop.
            DWORD ProcessId = 0;
            GetWindowThreadProcessId(Window, &ProcessId);
            const auto Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ProcessId);
            if (!Process)
                return false;
            wchar_t Image[MAX_PATH]{};
            DWORD Size = static_cast<DWORD>(std::size(Image));
            const bool Read = QueryFullProcessImageNameW(Process, 0, Image, &Size) != FALSE;
            CloseHandle(Process);
            if (!Read)
                return false;
            const std::wstring_view Path(Image, Size);
            const auto ImageName = Path.substr(Path.find_last_of(L'\\') + 1);
            return _wcsicmp(ImageName.data(), L"consent.exe") == 0 ||
                _wcsicmp(ImageName.data(), L"CredentialUIBroker.exe") == 0;
        }

    } // namespace

    namespace
    {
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
                    GetUserObjectInformationW(Previous_, UOI_NAME, PrevName, sizeof(PrevName), nullptr) != FALSE;
                if (HasPrevName && std::wstring_view(PrevName) == Desktop)
                {
                    // 当前线程已附着在目标活跃桌面，无需重复调用 SetThreadDesktop，避免 ERROR_BUSY 导致全部输入失效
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

            [[nodiscard]] auto Winlogon() const -> bool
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
    }

    // 专用零窗口纯 Win32 异步输入线程：
    // 1) 非阻塞环形队列 + 连续鼠标移动合并：网络/WebRTC 线程 <1µs 入队即返，永不阻塞视频/RTCP/心跳；
    // 2) 桌面句柄 250ms 缓存 + SendInput 失败即时重附：将 OpenInputDesktop 内核锁调用从 4000/s 降至 4/s。
    struct InputInjector::InputWorker
    {
        struct QueuedInput
        {
            Input Event{};
            Rect Screen{};
        };

        std::mutex Mutex;
        std::condition_variable Wake;
        std::condition_variable Done;
        std::deque<QueuedInput> Queue;
        std::function<void()> SyncTask;
        bool SyncPending = false;
        bool Stop = false;
        InputInjector* Owner = nullptr;
        HDESK AttachedDesktop = nullptr;
        bool AttachedWinlogon = false;
        Clock::time_point LastDesktopCheck{};
        std::thread Thread;

        explicit InputWorker(InputInjector* OwnerPtr) : Owner(OwnerPtr)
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
                            break;
                        if (SyncPending)
                        {
                            auto Fn = std::move(SyncTask);
                            Lock.unlock();
                            if (Fn)
                                Fn();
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

        ~InputWorker()
        {
            {
                std::scoped_lock Lock(Mutex);
                Stop = true;
            }
            Wake.notify_one();
            if (Thread.joinable())
                Thread.join();
        }

        bool EnsureAttachedDesktop(bool ForceRefresh)
        {
            const auto Now = Clock::now();
            if (!ForceRefresh && AttachedDesktop && Now - LastDesktopCheck < std::chrono::milliseconds(1000))
            {
                return true;
            }
            LastDesktopCheck = Now;
            HDESK InputDesk = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS);
            if (!InputDesk)
                InputDesk = OpenInputDesktop(0, FALSE, GENERIC_ALL);
            if (!InputDesk)
                return false;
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
            if (!AttachedDesktop || ForceRefresh || AttachedWinlogon != IsWinlogon)
            {
                HDESK Cur = GetThreadDesktop(GetCurrentThreadId());
                wchar_t CurName[32]{};
                const bool AlreadySame = Cur &&
                    GetUserObjectInformationW(Cur, UOI_NAME, CurName, sizeof(CurName), nullptr) != FALSE &&
                    std::wstring_view(CurName) == DeskName;
                if (!AlreadySame && !SetThreadDesktop(InputDesk))
                {
                    CloseDesktop(InputDesk);
                    return false;
                }
                if (AttachedDesktop)
                    CloseDesktop(AttachedDesktop);
                AttachedDesktop = InputDesk;
                AttachedWinlogon = IsWinlogon;
                return true;
            }
            CloseDesktop(InputDesk);
            return true;
        }

        void Enqueue(Input Event, Rect Screen)
        {
            {
                std::scoped_lock Lock(Mutex);
                if (Stop)
                    return;
                // 连续高频绝对移动与游戏相对移动自动合并，消除点击/高刷拖动与 FPS 视角旋转的排队延迟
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
                        // 满队保护仅淘汰最旧的可合并移动事件，绝不丢弃 Button/Key/Release 离散状态边沿
                        const auto MotionIt = std::find_if(Queue.begin(), Queue.end(),
                            [](const QueuedInput& Item)
                            {
                                return Item.Event.Kind == InputKind::Move ||
                                    Item.Event.Kind == InputKind::RelativeMove ||
                                    Item.Event.Kind == InputKind::RawRelativeMove;
                            });
                        if (MotionIt != Queue.end())
                            Queue.erase(MotionIt);
                    }
                    Queue.push_back({Event, Screen});
                }
            }
            Wake.notify_one();
        }

        void Run(std::function<void()> Fn)
        {
            std::unique_lock Lock(Mutex);
            SyncTask = std::move(Fn);
            SyncPending = true;
            Wake.notify_one();
            Done.wait(Lock, [this] { return !SyncPending; });
        }
    };

    InputInjector::InputInjector(InputDesktopScope Scope) : Scope_(Scope)
    {
        // 托管服务模式（AuthorizedConsoleDesktop）需要跨桌面句柄常驻线程，启用独立高优先级 InputWorker；
        // 普通用户模式（Default）保持同步返回精确的 UIPI/Clip/IntegrityBlocked 结果（高频鼠标已由 FastInputReceiver 独立线程隔离）。
        if (Scope_ == InputDesktopScope::AuthorizedConsoleDesktop)
            Worker_ = std::make_unique<InputWorker>(this);
    }

    InputInjector::~InputInjector()
    {
        ReleaseAll();
        if (PenDevice_)
        {
            const auto CleanupPen = [this]
            {
                using DestroyPenFn = VOID(WINAPI*)(HSYNTHETICPOINTERDEVICE);
                static const auto User32 = GetModuleHandleW(L"user32.dll");
                static const auto DestroyPen = User32
                    ? reinterpret_cast<DestroyPenFn>(GetProcAddress(User32, "DestroySyntheticPointerDevice"))
                    : nullptr;
                if (DestroyPen && PenDevice_)
                    DestroyPen(static_cast<HSYNTHETICPOINTERDEVICE>(PenDevice_));
                PenDevice_ = nullptr;
            };
            if (Worker_)
                Worker_->Run(CleanupPen);
            else
                CleanupPen();
        }
        Worker_.reset();
    }

    bool InputInjector::Apply(Input Event, Rect Screen, bool* IntegrityBlocked)
    {
        if (Worker_)
        {
            if (IntegrityBlocked)
                *IntegrityBlocked = false;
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

    bool InputInjector::ApplyOnWorkerThread(Input Event, Rect Screen)
    {
        if (Event.Kind == InputKind::Release)
        {
            ReleaseAllOnCurrentThread();
            return Keys.none() && Buttons.none();
        }
        if (Scope_ != InputDesktopScope::AuthorizedConsoleDesktop)
        {
            if (!UserDesktopActive())
                return false;
            UpdateDesktop(false);
            return ApplyEventCore(Event, Screen, false, nullptr);
        }
        if (!Worker_->EnsureAttachedDesktop(false))
            return false;
        UpdateDesktop(Worker_->AttachedWinlogon);
        if (ApplyEventCore(Event, Screen, Worker_->AttachedWinlogon, nullptr))
            return true;
        // 仅在真实注入失败（排除零位移无操作事件）时刷新一次桌面句柄并重试
        if (Event.Kind == InputKind::RawRelativeMove && Event.A == 0 && Event.B == 0)
            return false;
        if (Worker_->EnsureAttachedDesktop(true))
        {
            UpdateDesktop(Worker_->AttachedWinlogon);
            return ApplyEventCore(Event, Screen, Worker_->AttachedWinlogon, nullptr);
        }
        return false;
    }

    bool InputInjector::ApplyOnCurrentThread(Input Event, Rect Screen, bool* IntegrityBlocked)
    {
        if (IntegrityBlocked)
            *IntegrityBlocked = false;
        if (Event.Kind == InputKind::Release)
        {
            ReleaseAllOnCurrentThread();
            return Keys.none() && Buttons.none();
        }
        const ScopedInputDesktop Desktop(Scope_);
        if (!Desktop)
            return false;
        UpdateDesktop(Desktop.Winlogon());
        return ApplyEventCore(Event, Screen, Desktop.Winlogon(), IntegrityBlocked);
    }

    bool InputInjector::ApplyEventCore(Input Event, Rect Screen, bool IsWinlogon, bool* IntegrityBlocked)
    {
        switch (Event.Kind)
        {
        case InputKind::Move: {
            if (Screen.Width <= 0 || Screen.Height <= 0)
                return false;
            const auto X = Screen.X + (std::int64_t{Event.A} * (Screen.Width - 1) + 32767) / 65535;
            const auto Y = Screen.Y + (std::int64_t{Event.B} * (Screen.Height - 1) + 32767) / 65535;
            Pointer = std::array{static_cast<int>(X), static_cast<int>(Y)};
            const auto Move = AbsoluteMouseEvent({static_cast<LONG>(X), static_cast<LONG>(Y)}, false);
            return Move && Inject(*Move);
        }
        case InputKind::RelativeMove: {
            if (Screen.Width <= 0 || Screen.Height <= 0)
                return false;
            POINT Cursor{};
            if (Pointer)
                Cursor = {(*Pointer)[0], (*Pointer)[1]};
            else if (!GetCursorPos(&Cursor))
                return false;
            const auto X = std::clamp(static_cast<int>(Cursor.x) + static_cast<std::int16_t>(Event.A),
                Screen.X, Screen.X + Screen.Width - 1);
            const auto Y = std::clamp(static_cast<int>(Cursor.y) + static_cast<std::int16_t>(Event.B),
                Screen.Y, Screen.Y + Screen.Height - 1);
            const auto Point = Screen.Map(X, Y);
            if (!Point)
                return false;
            return ApplyEventCore({InputKind::Move, (*Point)[0], (*Point)[1]}, Screen, IsWinlogon, IntegrityBlocked);
        }
        case InputKind::RawRelativeMove: {
            // 游戏沉浸模式直接注入原生相对鼠标增量，并清除缓存绝对坐标防止随后点击触发镜头瞬移。
            Pointer.reset();
            const auto Dx = static_cast<std::int16_t>(Event.A);
            const auto Dy = static_cast<std::int16_t>(Event.B);
            if (!Dx && !Dy)
                return false;
            INPUT Move{};
            Move.type = INPUT_MOUSE;
            Move.mi.dx = static_cast<LONG>(Dx);
            Move.mi.dy = static_cast<LONG>(Dy);
            Move.mi.dwFlags = MOUSEEVENTF_MOVE;
            return Inject(Move);
        }
        case InputKind::Button: {
            if (!Event.A || Event.A > 5)
                return false;
            const bool Down = Event.B != 0;
            if (!Down && !Buttons.test(Event.A))
                return true;
            POINT Target{};
            if (Pointer)
                Target = {(*Pointer)[0], (*Pointer)[1]};
            else if (Down && !GetCursorPos(&Target))
                return false;
            const bool OnScreen = Screen.Map(Target.x, Target.y).has_value();
            RECT Clip{};
            const bool ClippedOut = GetClipCursor(&Clip) && Clip.right > Clip.left &&
                Clip.bottom > Clip.top && !PtInRect(&Clip, Target);
            if (Down)
            {
                if (!OnScreen || ClippedOut)
                    return false;
                // 授权控制台代理（LocalSystem）免调用 WindowFromPoint，彻底消除点击时跨进程 WM_NCHITTEST 同步卡顿
                if (Scope_ != InputDesktopScope::AuthorizedConsoleDesktop)
                {
                    const HWND Hit = WindowFromPoint(Target);
                    if (!IsWinlogon && SystemPromptWindow(Hit))
                        return true;
                    if (RequiresHigherIntegrity(Hit))
                    {
                        if (IntegrityBlocked)
                            *IntegrityBlocked = true;
                        return false;
                    }
                }
                if (Buttons.test(Event.A))
                {
                    if (!Inject(ButtonEvent(Event.A, false)))
                        return false;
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
                // Keep the position ordered with both edges so a drop lands at the final drag position.
                INPUT Events[]{*Move, Button};
                const auto Inserted = SendInput(2, Events, sizeof(INPUT));
                if (Inserted != 2 && (Down || !Inject(Button)))
                    return false;
            }
            else if (!Inject(Button))
                return false;
            Buttons.set(Event.A, Down);
            return true;
        }
        case InputKind::Wheel: {
            POINT Target{};
            if (Pointer)
                Target = {(*Pointer)[0], (*Pointer)[1]};
            else if (!GetCursorPos(&Target))
                return false;
            if (Scope_ != InputDesktopScope::AuthorizedConsoleDesktop && !IsWinlogon &&
                (SystemPromptWindow(GetForegroundWindow()) || SystemPromptWindow(WindowFromPoint(Target))))
                return true;
            if (!Screen.Map(Target.x, Target.y))
                return false;
            RECT Clip{};
            if (GetClipCursor(&Clip) && Clip.right > Clip.left && Clip.bottom > Clip.top &&
                !PtInRect(&Clip, Target))
                return false;
            INPUT Wheel{};
            Wheel.type = INPUT_MOUSE;
            Wheel.mi.dwFlags = Event.B ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL;
            Wheel.mi.mouseData = static_cast<DWORD>(static_cast<std::int16_t>(Event.A));
            if (!Pointer)
                return Inject(Wheel);
            const auto Move = AbsoluteMouseEvent(Target, Buttons.any());
            if (!Move)
                return Inject(Wheel);
            INPUT Events[]{*Move, Wheel};
            return SendInput(2, Events, sizeof(INPUT)) == 2;
        }
        case InputKind::Key: {
            if (!Event.A || Event.A >= 128)
                return false;
            const bool Extended = (Event.B & 2) != 0;
            const bool Down = (Event.B & 1) != 0;
            const auto Index = Event.A + (Extended ? 128 : 0);
            if (Down ? Scope_ != InputDesktopScope::AuthorizedConsoleDesktop && !IsWinlogon &&
                    SystemPromptWindow(GetForegroundWindow())
                     : !Keys.test(Index))
                return true;
            if (!Inject(KeyEvent(Event.A, Extended, Down)))
                return false;
            Keys.set(Index, Down);
            return true;
        }
        case InputKind::Text: {
            if (Scope_ != InputDesktopScope::AuthorizedConsoleDesktop && !IsWinlogon &&
                SystemPromptWindow(GetForegroundWindow()))
                return true;
            INPUT Events[2]{};
            Events[0].type = INPUT_KEYBOARD;
            Events[0].ki.wScan = Event.A;
            Events[0].ki.dwFlags = KEYEVENTF_UNICODE;
            Events[1] = Events[0];
            Events[1].ki.dwFlags |= KEYEVENTF_KEYUP;
            return SendInput(2, Events, sizeof(INPUT)) == 2;
        }
        case InputKind::Touch: {
            const unsigned Phase = (Event.A >> 12) & 0xFu;
            const unsigned Slot = (Event.B >> 12) & 0xFu;
            const unsigned X12 = Event.A & 0xFFFu;
            const unsigned Y12 = Event.B & 0xFFFu;
            if (Phase < 1 || Phase > 4 || Slot >= TouchContacts_.size() ||
                Screen.Width <= 0 || Screen.Height <= 0)
            {
                return false;
            }
            const auto ResetTouchDevice = [&]() -> bool
            {
                for (auto& Contact : TouchContacts_)
                    Contact.Active = false;
                TouchInitialized_ = InitializeTouchInjection(
                    static_cast<UINT32>(TouchContacts_.size()), TOUCH_FEEDBACK_DEFAULT) != FALSE;
                return TouchInitialized_;
            };
            if (!TouchInitialized_ && !ResetTouchDevice())
            {
                return false;
            }
            const auto Px = static_cast<int>(Screen.X +
                (std::int64_t{X12} * std::max(1, Screen.Width - 1) + 2047) / 4095);
            const auto Py = static_cast<int>(Screen.Y +
                (std::int64_t{Y12} * std::max(1, Screen.Height - 1) + 2047) / 4095);
            if (Phase == 1 && Scope_ != InputDesktopScope::AuthorizedConsoleDesktop)
            {
                const HWND Hit = WindowFromPoint({Px, Py});
                if (!IsWinlogon && SystemPromptWindow(Hit))
                {
                    return true;
                }
                if (RequiresHigherIntegrity(Hit))
                {
                    if (IntegrityBlocked)
                        *IntegrityBlocked = true;
                    return false;
                }
            }

            std::array<POINTER_TOUCH_INFO, 10> Batch{};
            UINT32 Count = 0;
            const auto FillContact = [&](unsigned Id, int Cx, int Cy, POINTER_FLAGS Flags)
            {
                auto& Info = Batch[Count++];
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
                // 按屏幕物理分辨率自适应触点接触半径（2.8K/2K 约 12px），避免 4px 过小导致 Windows 滑动与滚动识别迟钝
                const int ContactRadius = std::clamp(Screen.Width / 240, 6, 16);
                Info.rcContact.left = Cx - ContactRadius;
                Info.rcContact.right = Cx + ContactRadius;
                Info.rcContact.top = Cy - ContactRadius;
                Info.rcContact.bottom = Cy + ContactRadius;
            };

            auto& Target = TouchContacts_[Slot];
            if (Phase == 1)
            {
                // 若同槽位残留旧触点，先按 UPDATE 过渡避免 Windows 拒绝重复 DOWN
                const bool AlreadyActive = Target.Active;
                Target = {true, Px, Py};
                for (unsigned I = 0; I < TouchContacts_.size(); ++I)
                {
                    if (!TouchContacts_[I].Active)
                        continue;
                    const POINTER_FLAGS Flags = (I == Slot && !AlreadyActive)
                        ? (POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT)
                        : (POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT);
                    FillContact(I, TouchContacts_[I].X, TouchContacts_[I].Y, Flags);
                }
            }
            else if (Phase == 2)
            {
                if (!Target.Active)
                {
                    Target = {true, Px, Py};
                    for (unsigned I = 0; I < TouchContacts_.size(); ++I)
                    {
                        if (!TouchContacts_[I].Active)
                            continue;
                        const POINTER_FLAGS Flags = (I == Slot)
                            ? (POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT)
                            : (POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT);
                        FillContact(I, TouchContacts_[I].X, TouchContacts_[I].Y, Flags);
                    }
                }
                else
                {
                    Target.X = Px;
                    Target.Y = Py;
                    for (unsigned I = 0; I < TouchContacts_.size(); ++I)
                    {
                        if (!TouchContacts_[I].Active)
                            continue;
                        FillContact(I, TouchContacts_[I].X, TouchContacts_[I].Y,
                            POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT);
                    }
                }
            }
            else if (Phase == 4)
            {
                // Windows 11 InjectTouchInput 严禁传入 POINTER_FLAG_CANCELED（必返 ERROR_INVALID_PARAMETER=87
                // 且导致内核触点永久卡死）。取消手势时：若无其他活跃触点则直接重置注入器（无误点且零残留）；
                // 若仍有其他手指按住，则在原坐标用合法 POINTER_FLAG_UP 抬起该槽位。
                if (!Target.Active)
                    return true;
                bool OthersActive = false;
                for (unsigned I = 0; I < TouchContacts_.size(); ++I)
                {
                    if (I != Slot && TouchContacts_[I].Active)
                    {
                        OthersActive = true;
                        break;
                    }
                }
                if (!OthersActive)
                {
                    return ResetTouchDevice();
                }
                for (unsigned I = 0; I < TouchContacts_.size(); ++I)
                {
                    if (!TouchContacts_[I].Active)
                        continue;
                    FillContact(I, TouchContacts_[I].X, TouchContacts_[I].Y,
                        I == Slot ? POINTER_FLAG_UP
                                  : (POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT));
                }
                Target.Active = false;
            }
            else
            {
                // Phase == 3 (正常抬起)
                if (!Target.Active)
                    return true;
                Target.X = Px;
                Target.Y = Py;
                for (unsigned I = 0; I < TouchContacts_.size(); ++I)
                {
                    if (!TouchContacts_[I].Active)
                        continue;
                    FillContact(I, TouchContacts_[I].X, TouchContacts_[I].Y,
                        I == Slot ? POINTER_FLAG_UP
                                  : (POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT));
                }
                Target.Active = false;
            }
            if (!Count)
                return true;
            if (!InjectTouchInput(Count, Batch.data()))
            {
                // 内核超时（ERROR_TIMEOUT=1460）、桌面切换或状态失步时立即重建触控注入设备，
                // 彻底释放残留内核触点；若是新按下帧（Phase 1）则立刻重试一次，保证点击永不卡死。
                if (ResetTouchDevice() && Phase == 1)
                {
                    Count = 0;
                    TouchContacts_[Slot] = {true, Px, Py};
                    FillContact(Slot, Px, Py,
                        POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT);
                    if (InjectTouchInput(Count, Batch.data()))
                    {
                        return true;
                    }
                    TouchContacts_[Slot].Active = false;
                }
                return false;
            }
            return true;
        }
        case InputKind::PenPressure: {
            PenPressure_ = std::min<unsigned>(Event.A, 1024u);
            PenTiltX_ = std::clamp(static_cast<int>(Event.B >> 8) - 90, -90, 90);
            PenTiltY_ = std::clamp(static_cast<int>(Event.B & 0xFFu) - 90, -90, 90);
            return true;
        }
        case InputKind::Pen: {
            const unsigned Phase = (Event.A >> 12) & 0xFu;
            const unsigned FlagsBits = (Event.B >> 12) & 0xFu;
            const unsigned X12 = Event.A & 0xFFFu;
            const unsigned Y12 = Event.B & 0xFFFu;
            if (Phase < 1 || Phase > 4 || Screen.Width <= 0 || Screen.Height <= 0)
                return false;
            using CreatePenFn = HSYNTHETICPOINTERDEVICE(WINAPI*)(POINTER_INPUT_TYPE, ULONG, POINTER_FEEDBACK_MODE);
            using InjectPenFn = BOOL(WINAPI*)(HSYNTHETICPOINTERDEVICE, const POINTER_TYPE_INFO*, UINT32);
            static const auto User32 = GetModuleHandleW(L"user32.dll");
            static const auto CreatePen = User32
                ? reinterpret_cast<CreatePenFn>(GetProcAddress(User32, "CreateSyntheticPointerDevice"))
                : nullptr;
            static const auto InjectPen = User32
                ? reinterpret_cast<InjectPenFn>(GetProcAddress(User32, "InjectSyntheticPointerInput"))
                : nullptr;
            if (!CreatePen || !InjectPen)
                return false;
            if (!PenDevice_)
            {
                PenDevice_ = CreatePen(PT_PEN, 1, POINTER_FEEDBACK_DEFAULT);
                if (!PenDevice_)
                    return false;
            }
            const auto Px = static_cast<int>(Screen.X +
                (std::int64_t{X12} * std::max(1, Screen.Width - 1) + 2047) / 4095);
            const auto Py = static_cast<int>(Screen.Y +
                (std::int64_t{Y12} * std::max(1, Screen.Height - 1) + 2047) / 4095);
            PenLastX_ = Px;
            PenLastY_ = Py;
            if (Phase == 1 && Scope_ != InputDesktopScope::AuthorizedConsoleDesktop)
            {
                const HWND Hit = WindowFromPoint({Px, Py});
                if (!IsWinlogon && SystemPromptWindow(Hit))
                    return true;
                if (RequiresHigherIntegrity(Hit))
                {
                    if (IntegrityBlocked)
                        *IntegrityBlocked = true;
                    return false;
                }
            }
            POINTER_TYPE_INFO Info{};
            Info.type = PT_PEN;
            Info.penInfo.pointerInfo.pointerType = PT_PEN;
            Info.penInfo.pointerInfo.pointerId = 0;
            Info.penInfo.pointerInfo.ptPixelLocation.x = Px;
            Info.penInfo.pointerInfo.ptPixelLocation.y = Py;
            if (Phase == 1)
            {
                Info.penInfo.pointerInfo.pointerFlags =
                    (PenActive_ ? POINTER_FLAG_UPDATE : POINTER_FLAG_DOWN) | POINTER_FLAG_INRANGE |
                    POINTER_FLAG_INCONTACT;
                PenActive_ = true;
            }
            else if (Phase == 2)
            {
                Info.penInfo.pointerInfo.pointerFlags =
                    (PenActive_ ? POINTER_FLAG_UPDATE : POINTER_FLAG_DOWN) | POINTER_FLAG_INRANGE |
                    POINTER_FLAG_INCONTACT;
                PenActive_ = true;
            }
            else if (Phase == 3)
            {
                Info.penInfo.pointerInfo.pointerFlags = POINTER_FLAG_UP | POINTER_FLAG_INRANGE;
                PenActive_ = false;
            }
            else
            {
                Info.penInfo.pointerInfo.pointerFlags = POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE;
                PenActive_ = false;
            }
            Info.penInfo.penFlags = PEN_FLAG_NONE;
            if ((FlagsBits & 1u) != 0)
                Info.penInfo.penFlags |= PEN_FLAG_BARREL;
            if ((FlagsBits & 2u) != 0)
                Info.penInfo.penFlags |= PEN_FLAG_ERASER;
            Info.penInfo.penMask = PEN_MASK_PRESSURE | PEN_MASK_TILT_X | PEN_MASK_TILT_Y;
            Info.penInfo.pressure = (Phase == 3 || Phase == 4) ? 0u : std::clamp(PenPressure_, 1u, 1024u);
            Info.penInfo.tiltX = PenTiltX_;
            Info.penInfo.tiltY = PenTiltY_;
            return InjectPen(static_cast<HSYNTHETICPOINTERDEVICE>(PenDevice_), &Info, 1) != FALSE;
        }
        case InputKind::Release:
        case InputKind::CaptureCursor:
        case InputKind::DisplayTarget:
            break;
        }
        return false;
    }

    void InputInjector::ReleaseAll()
    {
        if (Worker_)
        {
            Worker_->Run([this] { ReleaseAllOnCurrentThread(); });
            return;
        }
        ReleaseAllOnCurrentThread();
    }

    void InputInjector::ReleaseAllOnCurrentThread()
    {
        Pointer.reset();
        const bool HasTouch = std::ranges::any_of(TouchContacts_, [](const auto& C) { return C.Active; });
        if (Keys.none() && Buttons.none() && !HasTouch && !PenActive_)
        {
            return;
        }
        const ScopedInputDesktop Desktop(Scope_);
        if (!Desktop)
        {
            for (auto& Contact : TouchContacts_)
                Contact.Active = false;
            TouchInitialized_ = false;
            PenActive_ = false;
            return;
        }
        UpdateDesktop(Desktop.Winlogon());
        if (PenActive_ && PenDevice_)
        {
            using InjectPenFn = BOOL(WINAPI*)(HSYNTHETICPOINTERDEVICE, const POINTER_TYPE_INFO*, UINT32);
            static const auto User32 = GetModuleHandleW(L"user32.dll");
            static const auto InjectPen = User32
                ? reinterpret_cast<InjectPenFn>(GetProcAddress(User32, "InjectSyntheticPointerInput"))
                : nullptr;
            if (InjectPen)
            {
                POINTER_TYPE_INFO Up{};
                Up.type = PT_PEN;
                Up.penInfo.pointerInfo.pointerType = PT_PEN;
                Up.penInfo.pointerInfo.pointerId = 0;
                Up.penInfo.pointerInfo.ptPixelLocation.x = PenLastX_;
                Up.penInfo.pointerInfo.ptPixelLocation.y = PenLastY_;
                Up.penInfo.pointerInfo.pointerFlags = POINTER_FLAG_UP;
                InjectPen(static_cast<HSYNTHETICPOINTERDEVICE>(PenDevice_), &Up, 1);
            }
            PenActive_ = false;
        }
        if (HasTouch)
        {
            for (auto& Contact : TouchContacts_)
                Contact.Active = false;
            // 通过重调 InitializeTouchInjection 静默清空内核残留触点（不触发误点击，亦不触发 ERROR 87）
            TouchInitialized_ = InitializeTouchInjection(
                static_cast<UINT32>(TouchContacts_.size()), TOUCH_FEEDBACK_DEFAULT) != FALSE;
        }
        for (unsigned Index = 1; Index < Buttons.size(); ++Index)
            if (Buttons.test(Index) && Inject(ButtonEvent(Index, false)))
                Buttons.reset(Index);
        for (unsigned Index = 1; Index < Keys.size(); ++Index)
            if (Keys.test(Index) && Inject(KeyEvent(Index % 128, Index >= 128, false)))
                Keys.reset(Index);
    }

    bool InputInjector::CoveredBySystemPrompt() const
    {
        if (Scope_ == InputDesktopScope::AuthorizedConsoleDesktop)
        {
            return false;
        }
        if (SystemPromptWindow(GetForegroundWindow()))
            return true;
        // 统一使用线程安全的 GetCursorPos，避免与 InputWorker 线程修改 Pointer 产生数据竞争。
        POINT Cursor{};
        return GetCursorPos(&Cursor) && SystemPromptWindow(WindowFromPoint(Cursor));
    }

    auto InputInjector::UpdateDesktop(bool Winlogon) -> void
    {
        if (Winlogon_ != Winlogon)
        {
            Keys.reset();
            Buttons.reset();
            Pointer.reset();
            Winlogon_ = Winlogon;
        }
    }

    struct SessionWindow::State : std::enable_shared_from_this<State>
    {
        explicit State(SessionCallbacks C) : Callbacks(std::move(C))
        {
        }

        SessionCallbacks Callbacks;
        HWND Window = nullptr, Surface = nullptr, Status = nullptr, MetricsLabel = nullptr, Panel = nullptr,
             SubPanel = nullptr, LeafPanel = nullptr, ModeScrollView = nullptr, MenuButton = nullptr;
        HWND Renderer = nullptr, ToolPane = nullptr;
        std::map<unsigned, HWND> EmbeddedRenderers;
        std::map<unsigned, std::pair<unsigned, unsigned>> EmbeddedSizes;
        unsigned ActiveEmbeddedDisplay = 0;
        int ToolPaneHeight = 492;
        std::array<HWND, CaptionHits.size()> CaptionButtons{};
        std::array<HWND, MaxSessionDisplays> TabButtons{};
        HWND NewDisplay = nullptr;
        RECT TabBounds{};
        unsigned DragDisplay = 0;
        POINT DragStart{};
        HWND Retry = nullptr, Notice = nullptr, Report = nullptr, Chart = nullptr, TransitionCover = nullptr;
        HFONT Font = nullptr, CaptionFont = nullptr, SmallFont = nullptr, HeadingFont = nullptr,
              IconFont = nullptr;
        HWND HoveredButton = nullptr;
        LRESULT CaptionHover = HTNOWHERE, CaptionPress = HTNOWHERE;
        bool DarkTheme = false;
        bool MicaActive = false;
        detail::SessionPalette Colors = detail::SelectSessionPalette(false, false);
        SessionMetrics LatestMetrics{};
        std::wstring CachedTelemetry;
        std::vector<ScreenSize> SortedModes;
        std::optional<Input> PendingMove;
        Clock::time_point LastMoveEmit{};
        Clock::time_point LastChartUpdate{};
        TouchGesture Touch;
        bool Trackpad = false, RelativePointer = false;
        bool GameMouseLocked = false;
        bool RawMouseRegistered = false;
        bool LastInputTouch = false;
        std::optional<bool> CaptureCursorVisible;
        UINT_PTR InputEpoch = 1;
        bool MovePosted = false, InputTouched = false;
        std::bitset<6> Captured;
        std::bitset<256> PressedKeys;
        WINDOWPLACEMENT Placement{};
        HWND FocusBeforeFullscreen = nullptr;
        RECT StageBounds{};
        RECT MainMenuBounds{}, SubmenuBounds{}, LeafBounds{};
        bool SubOpensLeft = false, LeafOpensLeft = false;
        std::optional<POINT> SubmenuOrigin, LastMenuPointer, LeafOrigin, LastSubPointer;
        unsigned DeferredMenuAction = 0, DeferredLeafAction = 0;
        int ModeScrollY = 0, ModeHoverIdx = -1;
        bool ModeScrollbarHover = false, ModeThumbDragging = false;
        int ModeThumbDragStartY = 0, ModeThumbDragStartScroll = 0;
        PanelPage LeafPage = PanelPage::Menu;
        unsigned VideoWidth = 0, VideoHeight = 0;
        std::shared_ptr<const media::VideoStill> TransitionStill;
        bool Ready = false, Fullscreen = false, Closing = false, InputCovered = false;
        bool InputPaused = false, ViewOnly = false;
        bool DockVisible = false, PanelOpen = false, ConnectionDetails = false, LocalDialog = false;
        bool ExternalPanelOpen = false;
        bool IntegratedFrame = false, MovingWindow = false;
        bool InitialFitPending = true;
        unsigned InitialSourceWidth = 0, InitialSourceHeight = 0;
        SessionPreferences Preferences;
        std::bitset<256> LocalKeys;
        PanelPage Page = PanelPage::Menu;
        bool CanRetry = false, ClipboardReady = false;
        bool ClipboardSync = false;
        bool AudioShared = false, AudioMuted = false;
        bool PrivacyBlank = false, Recording = false, TrueColor = false, VoiceUplinkActive = false;
        unsigned Display = 0;
        std::vector<DisplayMode> Displays;
        std::vector<unsigned> DetachedDisplays;
        QualityMode Quality = QualityMode::Custom;
        unsigned ConfiguredFps = 60, ConfiguredKbps = 0, MaxFps = 60;
        unsigned SourceRefresh = 0, MaxBitrateMbps = 50;
        bool AdjustingBitrate = false;
        bool DisplayStreams = false;
        ScreenSize SourceSize{};
        std::optional<ScreenModes> ModeOptions;
        std::optional<ScreenScales> ScaleOptions;
        std::optional<Clock::time_point> ConnectedSince;
        std::uint64_t ToolsGeneration = 0;
        std::uint64_t SessionRevision = 0;
        bool FilesAvailable = false;
        detail::SessionPerformancePanel Performance;
        std::wstring LastReport;
        std::wstring DeviceName;
        std::wstring LastStatus = L"正在验证设备…";
        int ReportWheelRemainder = 0;
        UINT CachedDpi = 96;
        mutable HMONITOR CachedLocalMonitor = nullptr;
        mutable ScreenSize CachedLocalSize{};

        void RefreshCachedDpi()
        {
            const UINT Dpi = Window ? GetDpiForWindow(Window) : 96u;
            CachedDpi = Dpi ? Dpi : 96u;
            CachedLocalMonitor = nullptr;
        }

        int Scaled(int Dip) const
        {
            return MulDiv(Dip, static_cast<int>(CachedDpi ? CachedDpi : 96u), 96);
        }

        int CaptionButtonsWidth() const
        {
            return IntegratedFrame && !Fullscreen
                ? Scaled(CaptionButtonWidth) * static_cast<int>(CaptionButtons.size())
                : 0;
        }

        void ApplyCaptionFrame() const
        {
            // Win11 原生透明效果（Mica / Mica Alt）要求 DWM 玻璃帧延展至整个客户区（MARGINS{-1}），
            // 仅顶栏区域在 WM_ERASEBKGND 清为 alpha=0 透出原生 Mica，视频区仍由子窗口完整覆盖。
            const MARGINS Margins = IntegratedFrame && !Fullscreen
                ? (MicaActive ? MARGINS{-1, -1, -1, -1} : MARGINS{0, 0, 1, 0})
                : MARGINS{0, 0, 0, 0};
            DwmExtendFrameIntoClientArea(Window, &Margins);
        }

        HWND CaptionButton(LRESULT Hit) const
        {
            const auto Found = std::ranges::find(CaptionHits, Hit);
            return Found == CaptionHits.end()
                ? nullptr
                : CaptionButtons[static_cast<std::size_t>(Found - CaptionHits.begin())];
        }

        void SetCaptionHover(LRESULT Hit)
        {
            const auto Target = CaptionButton(Hit);
            if (!Target)
                Hit = HTNOWHERE;
            const auto Previous = std::exchange(CaptionHover, Hit);
            if (Previous == Hit)
                return;
            if (const auto Button = CaptionButton(Previous))
                InvalidateRect(Button, nullptr, FALSE);
            if (Target)
                InvalidateRect(Target, nullptr, FALSE);
        }

        void RunCaptionButton(LRESULT Hit)
        {
            if (!IsWindowEnabled(Window) || Closing)
                return;
            const auto Action = Hit == HTMINBUTTON ? SC_MINIMIZE
                : Hit == HTCLOSE                   ? SC_CLOSE
                : IsZoomed(Window)                 ? SC_RESTORE
                                                   : SC_MAXIMIZE;
            Release();
            if (Window)
                PostMessageW(Window, WM_SYSCOMMAND, Action, 0);
        }

        LRESULT CaptionHit(POINT Point) const
        {
            RECT Area{};
            GetClientRect(Window, &Area);
            ScreenToClient(Window, &Point);
            if (!PtInRect(&Area, Point))
                return HTNOWHERE;
            if (!IsZoomed(Window))
            {
                const auto Dpi = GetDpiForWindow(Window);
                const int Pad = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, Dpi);
                const int Width = GetSystemMetricsForDpi(SM_CXSIZEFRAME, Dpi) + Pad;
                const int Height = GetSystemMetricsForDpi(SM_CYSIZEFRAME, Dpi) + Pad;
                const int ButtonsLeft = Area.right - CaptionButtonsWidth();
                const int Edge = Scaled(2);
                const bool OnCaptionButtons = Point.y >= 0 && Point.y < Scaled(CaptionHeight) &&
                    Point.x >= ButtonsLeft && Point.x < Area.right - Edge;
                if (!OnCaptionButtons)
                {
                    const bool Left = Point.x < Width, Right = Point.x >= Area.right - Width;
                    if (Point.y < Height)
                        return Left ? HTTOPLEFT : Right ? HTTOPRIGHT : HTTOP;
                    if (Point.y >= Area.bottom - Height)
                        return Left ? HTBOTTOMLEFT : Right ? HTBOTTOMRIGHT : HTBOTTOM;
                    if (Left)
                        return HTLEFT;
                    if (Right)
                        return HTRIGHT;
                }
            }
            if (Point.y >= Scaled(CaptionHeight))
                return HTCLIENT;
            const int ButtonsLeft = Area.right - CaptionButtonsWidth();
            if (Point.x >= ButtonsLeft)
            {
                const auto Index = std::min<std::size_t>(
                    static_cast<std::size_t>((Point.x - ButtonsLeft) / std::max(1, Scaled(CaptionButtonWidth))),
                    CaptionHits.size() - 1);
                return CaptionHits[Index];
            }
            const auto HitChild = [&](HWND Child)
            {
                if (!Child || !IsWindowVisible(Child))
                    return false;
                RECT Box{};
                if (!GetWindowRect(Child, &Box))
                    return false;
                MapWindowPoints(nullptr, Window, reinterpret_cast<LPPOINT>(&Box), 2);
                return PtInRect(&Box, Point) != FALSE;
            };
            if (HitChild(MenuButton) || HitChild(NewDisplay))
                return HTCLIENT;
            for (const auto Tab : TabButtons)
            {
                if (HitChild(Tab))
                    return HTCLIENT;
            }
            return HTCAPTION;
        }

        void UpdateCaptionText() const
        {
            std::wstring Text;
            if (Closing)
                Text = L"正在退出";
            else if (CanRetry)
                Text = L"连接已结束";
            else if (!Ready)
                Text = ConnectedSince ? L"正在恢复" : L"正在连接";
            else if (ConnectedSince)
            {
                const auto Seconds =
                    std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - *ConnectedSince).count();
                wchar_t Time[32]{};
                swprintf_s(Time, L"%02lld:%02lld:%02lld", Seconds / 3600, Seconds / 60 % 60, Seconds % 60);
                Text = Time;
            }
            wchar_t Previous[40]{};
            GetWindowTextW(Status, Previous, static_cast<int>(std::size(Previous)));
            if (Text != Previous)
                SetWindowTextW(Status, Text.c_str());
        }

        ScreenSize LocalScreenSize() const
        {
            const auto Monitor = MonitorFromWindow(Window, MONITOR_DEFAULTTONEAREST);
            if (Monitor && Monitor == CachedLocalMonitor && CachedLocalSize.Width >= 640 &&
                CachedLocalSize.Height >= 480)
            {
                return CachedLocalSize;
            }
            if (const auto Info = ReadDisplayInfo(reinterpret_cast<std::uintptr_t>(Monitor));
                Info.Bounds.Width > 0 && Info.Bounds.Height > 0)
            {
                CachedLocalMonitor = Monitor;
                CachedLocalSize = {static_cast<unsigned>(Info.Bounds.Width),
                    static_cast<unsigned>(Info.Bounds.Height)};
                return CachedLocalSize;
            }
            MONITORINFO Fallback{sizeof(Fallback)};
            if (!GetMonitorInfoW(Monitor, &Fallback))
                return {};
            const auto& Area = Fallback.rcMonitor;
            CachedLocalMonitor = Monitor;
            CachedLocalSize = {static_cast<unsigned>(Area.right - Area.left),
                static_cast<unsigned>(Area.bottom - Area.top)};
            return CachedLocalSize;
        }

        static std::wstring SizeLabel(ScreenSize Size)
        {
            if (!Size.Width || !Size.Height)
                return {};
            return std::to_wstring(Size.Width) + L" × " + std::to_wstring(Size.Height);
        }

        bool TabsVisible() const
        {
            // 主显示器标签已迁入顶栏时间右侧，不再占用独立的第二行高度，窗口更紧凑
            return false;
        }

        void LayoutTabs(int)
        {
            // TabBounds 由 LayoutCaption 根据可见顶栏标签动态计算，确保点击主显示器/副屏标签稳定生效。
        }

        std::wstring FormatTelemetryText() const
        {
            if (!Ready)
                return {};
            std::wstring Out;
            const double Fps = LatestMetrics.ReceiveFps >= 0.0 ? LatestMetrics.ReceiveFps : LatestMetrics.SendFps;
            if (Fps >= 0.0)
            {
                wchar_t Buf[32]{};
                swprintf_s(Buf, L"%.0f fps", Fps);
                Out += Buf;
            }
            const double Rtt = LatestMetrics.FastInputActive && LatestMetrics.InputRttMs >= 0.0
                ? LatestMetrics.InputRttMs
                : LatestMetrics.MediaRttMs >= 0.0 ? LatestMetrics.MediaRttMs
                                                  : LatestMetrics.SignalingRttMs;
            if (Rtt >= 0.0)
            {
                wchar_t Buf[32]{};
                if (Rtt < 10.0)
                    swprintf_s(Buf, L"%.1f ms", Rtt);
                else
                    swprintf_s(Buf, L"%.0f ms", Rtt);
                if (!Out.empty())
                    Out += L"  ·  ";
                Out += Buf;
            }
            if (LatestMetrics.RtpMbps > 0.05)
            {
                wchar_t Buf[32]{};
                swprintf_s(Buf, L"%.1f Mbps", LatestMetrics.RtpMbps);
                if (!Out.empty())
                    Out += L"  ·  ";
                Out += Buf;
            }
            if (!LatestMetrics.Codec.empty())
            {
                if (!Out.empty())
                    Out += L"  ·  ";
                Out += LatestMetrics.Codec;
            }
            return Out;
        }

        std::pair<unsigned, unsigned> ActiveVideoSize() const
        {
            if (ActiveEmbeddedDisplay != 0)
            {
                if (const auto It = EmbeddedSizes.find(ActiveEmbeddedDisplay);
                    It != EmbeddedSizes.end() && It->second.first >= 64 && It->second.second >= 64)
                {
                    return It->second;
                }
            }
            return {VideoWidth, VideoHeight};
        }

        void ChooseDisplay(unsigned Id)
        {
            const auto Screen = std::ranges::find(Displays, Id, &DisplayMode::Id);
            if (Screen == Displays.end() || !CanControl() || !Callbacks.SelectDisplay)
                return;
            DismissPanel();
            if (!IsCurrentDisplay(*Screen) && CanControl())
                Callbacks.SelectDisplay(Id);
            if (CanControl())
                FocusLocal(Surface);
        }

        void StepDisplay(int Delta)
        {
            if (Displays.size() < 2 || !CanControl())
                return;
            const auto Current = std::ranges::find_if(Displays,
                [this](const DisplayMode& Mode) { return IsCurrentDisplay(Mode); });
            const auto Count = static_cast<int>(Displays.size());
            const auto Index = static_cast<int>(Current - Displays.begin());
            ChooseDisplay(Displays[(Index + Count + Delta) % Count].Id);
        }

        void FitInitialWindow()
        {
            if (!InitialFitPending || !InitialSourceWidth || !InitialSourceHeight || Fullscreen ||
                IsIconic(Window) || IsZoomed(Window))
                return;
            MONITORINFO Monitor{sizeof(Monitor)};
            RECT Current{};
            if (!GetMonitorInfoW(MonitorFromWindow(Window, MONITOR_DEFAULTTONEAREST), &Monitor) ||
                !GetWindowRect(Window, &Current))
                return;
            RECT Frame{};
            if (!IntegratedFrame &&
                !AdjustWindowRectExForDpi(&Frame, static_cast<DWORD>(GetWindowLongPtrW(Window, GWL_STYLE)),
                    FALSE, static_cast<DWORD>(GetWindowLongPtrW(Window, GWL_EXSTYLE)),
                    GetDpiForWindow(Window)))
                return;
            const int FrameWidth = Frame.right - Frame.left;
            const int FrameHeight =
                Frame.bottom - Frame.top + Scaled(CaptionHeight + (TabsVisible() ? 32 : 0));
            const auto& Work = Monitor.rcWork;
            const int WorkWidth = Work.right - Work.left, WorkHeight = Work.bottom - Work.top;
            if (WorkWidth <= FrameWidth || WorkHeight <= FrameHeight)
                return;
            const int LimitWidth =
                static_cast<int>(std::min(InitialSourceWidth, static_cast<unsigned>(WorkWidth - FrameWidth)));
            const int LimitHeight = static_cast<int>(
                std::min(InitialSourceHeight, static_cast<unsigned>(WorkHeight - FrameHeight)));
            const auto Video =
                FitVideo({0, 0, LimitWidth, LimitHeight}, InitialSourceWidth, InitialSourceHeight);
            const int Width =
                std::clamp(Video.Width + FrameWidth, std::min(Scaled(400), WorkWidth), WorkWidth);
            const int Height =
                std::clamp(Video.Height + FrameHeight, std::min(Scaled(410), WorkHeight), WorkHeight);
            const auto Left = std::clamp(Current.left, Work.left, Work.right - Width);
            const auto Top = std::clamp(Current.top, Work.top, Work.bottom - Height);
            InitialFitPending = false;
            if (!SetWindowPos(Window, nullptr, Left, Top, Width, Height, SWP_NOACTIVATE | SWP_NOZORDER))
                InitialFitPending = true;
        }

        HWND Child(const wchar_t* Cls, const wchar_t* Label, DWORD Style, unsigned Id,
            HWND Parent = nullptr) const
        {
            return CreateWindowExW(0, Cls, Label, WS_CHILD | Style, 0, 0, 1, 1, Parent ? Parent : Window,
                reinterpret_cast<HMENU>(static_cast<UINT_PTR>(Id)), GetModuleHandleW(nullptr), nullptr);
        }

        HWND Control(unsigned Id) const
        {
            if (Id == ModeListId && ModeScrollView)
                return ModeScrollView;
            if (Panel)
                if (const auto Found = GetDlgItem(Panel, static_cast<int>(Id)))
                    return Found;
            if (SubPanel)
                if (const auto Found = GetDlgItem(SubPanel, static_cast<int>(Id)))
                    return Found;
            if (LeafPanel)
                if (const auto Found = GetDlgItem(LeafPanel, static_cast<int>(Id)))
                    return Found;
            return nullptr;
        }

        bool IsMenuPopup(HWND Target) const noexcept
        {
            return Target && (Target == Panel || Target == SubPanel || Target == LeafPanel);
        }

        bool IsToolPopup(HWND Target) const noexcept
        {
            return ToolPane && Target && (Target == ToolPane || IsChild(ToolPane, Target));
        }

        bool ReportVisible() const
        {
            return PanelOpen && Page == PanelPage::Connection;
        }

        int WrappedHeight(std::wstring_view Text, int Width, int MaxLines) const
        {
            const auto Dc = GetDC(Window);
            if (!Dc)
                return Scaled(20);
            const auto Previous = Font ? SelectObject(Dc, Font) : nullptr;
            TEXTMETRICW Metrics{};
            GetTextMetricsW(Dc, &Metrics);
            RECT Bounds{0, 0, std::max(1, Width), 0};
            DrawTextW(Dc, Text.data(), static_cast<int>(Text.size()), &Bounds,
                DT_CALCRECT | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX);
            if (Previous)
                SelectObject(Dc, Previous);
            ReleaseDC(Window, Dc);
            const int Line = std::max(1L, Metrics.tmHeight);
            return std::clamp(static_cast<int>(Bounds.bottom), Line, MaxLines * Line);
        }

        void LayoutPanel()
        {
            if (!PanelOpen || !Panel)
            {
                if (Panel)
                    ShowWindow(Panel, SW_HIDE);
                if (SubPanel)
                    ShowWindow(SubPanel, SW_HIDE);
                if (LeafPanel)
                    ShowWindow(LeafPanel, SW_HIDE);
                MainMenuBounds = {};
                SubmenuBounds = {};
                LeafBounds = {};
                return;
            }
            const int Margin = Scaled(8), Gap = Scaled(6), RowGap = Scaled(2), Pad = Scaled(6);
            MONITORINFO Monitor{sizeof(Monitor)};
            RECT Work{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
            if (GetMonitorInfoW(MonitorFromWindow(Window, MONITOR_DEFAULTTONEAREST), &Monitor))
                Work = Monitor.rcWork;
            const int WorkW = std::max(1, static_cast<int>(Work.right - Work.left));
            const int WorkH = std::max(1, static_cast<int>(Work.bottom - Work.top));
            const int MaxH = std::max(120, WorkH - 2 * Margin);

            // 1 级菜单（Panel）：紧贴「控制中心」按钮正下方右对齐弹出（全屏时在控制中心正下方居中弹出）
            RECT MenuBtnRect{};
            if (!GetWindowRect(MenuButton, &MenuBtnRect))
            {
                GetWindowRect(Window, &MenuBtnRect);
                MenuBtnRect.top += Scaled(CaptionHeight);
                MenuBtnRect.bottom = MenuBtnRect.top;
            }
            const int MainWidth = std::min(Scaled(236), WorkW - 2 * Margin);
            const int ActionCount = static_cast<int>(MenuActions.size());
            const int GroupGap = Scaled(7);
            const int MainRow = Scaled(34);
            const int MainHeight = std::min(MaxH, 2 * Pad + ActionCount * MainRow + (ActionCount - 1) * RowGap + GroupGap);
            int MainX = Fullscreen
                ? (static_cast<int>(MenuBtnRect.left + MenuBtnRect.right) - MainWidth) / 2
                : static_cast<int>(MenuBtnRect.right) - MainWidth;
            MainX = std::clamp(MainX, static_cast<int>(Work.left) + Margin,
                std::max(static_cast<int>(Work.left) + Margin, static_cast<int>(Work.right) - Margin - MainWidth));
            int MainYScreen = static_cast<int>(MenuBtnRect.bottom) + Scaled(4);
            if (MainYScreen + MainHeight > Work.bottom - Margin)
                MainYScreen = std::max(static_cast<int>(Work.top) + Margin, static_cast<int>(Work.bottom) - Margin - MainHeight);

            MainMenuBounds = {MainX, MainYScreen, MainX + MainWidth, MainYScreen + MainHeight};
            SetWindowPos(Panel, HWND_TOP, MainX, MainYScreen, MainWidth, MainHeight, SWP_NOACTIVATE | SWP_SHOWWINDOW);

            std::bitset<256> Visible;
            const auto PlaceIn = [&](HWND Container, unsigned Id, int Left, int Y, int W, int H)
            {
                const auto Child = Control(Id);
                if (!Child)
                    return;
                if (GetParent(Child) != Container)
                    SetParent(Child, Container);
                if (Id < Visible.size())
                    Visible.set(Id);
                MoveWindow(Child, Left, Y, std::max(1, W), std::max(1, H), TRUE);
                if (!(GetWindowLongPtrW(Child, GWL_STYLE) & WS_VISIBLE))
                    ShowWindow(Child, SW_SHOWNA);
            };

            int MainY = Pad;
            int ActiveRowTop = Pad;
            const unsigned ActiveMainId = MenuAction(Page);
            for (const auto Id : MenuActions)
            {
                if (Id == FullscreenId)
                    MainY += GroupGap;
                if (Id == ActiveMainId)
                    ActiveRowTop = MainY;
                PlaceIn(Panel, Id, Pad, MainY, MainWidth - 2 * Pad, MainRow);
                MainY += MainRow + RowGap;
            }

            // 2 级菜单（SubPanel）：贴靠 1 级触发项；物理屏幕右侧放不下时自动向左侧展开
            const bool ShowSubmenu = Page != PanelPage::Menu && !ToolPane;
            const bool CanDetach = DisplayStreams && Displays.size() > 1 && Callbacks.DetachDisplay;
            const int DisplayRows = static_cast<int>(std::clamp<std::size_t>(Displays.size(), 1, 4));
            const int Header = Scaled(32), CompactHeight = Scaled(30);
            const int PreferredSub = Page == PanelPage::Connection ? 476
                : Page == PanelPage::Displays
                ? 22 + 40 * DisplayRows + (Callbacks.OpenDisplays ? 36 : 0) + (CanDetach ? 36 : 0) +
                    (Callbacks.ScreenResolution ? 104 : 0) + (Callbacks.ScreenScale ? 104 : 0)
                : Page == PanelPage::Presets ? (Callbacks.QuickQuality ? 344
                                                   : Callbacks.QualityProfile ? 164
                                                                              : 196)
                : Page == PanelPage::Tools   ? 198
                : Page == PanelPage::Window || Page == PanelPage::Security || Page == PanelPage::Audio ? 92
                : Page == PanelPage::Peripherals
                ? 50
                : 192;
            const int SubWidth = std::min(Scaled(ToolPane ? 420 : (Page == PanelPage::Connection ? 372 : 284)),
                WorkW - 2 * Margin);
            const int SubHeight = std::min(MaxH, Scaled(ToolPane ? ToolPaneHeight : PreferredSub));
            const bool FitsRight = MainMenuBounds.right + Gap + SubWidth <= Work.right - Margin;
            const bool FitsLeft = MainMenuBounds.left - Gap - SubWidth >= Work.left + Margin;
            const bool HasLeaf = !ToolPane &&
                (Page == PanelPage::Displays || Page == PanelPage::Peripherals || Page == PanelPage::Tools);
            const int ReserveLeaf = Scaled(232);
            const bool CascadeFitsRight = MainMenuBounds.right + Gap + SubWidth + Gap + ReserveLeaf <= Work.right - Margin;
            const bool CascadeFitsLeft = MainMenuBounds.left - Gap - SubWidth - Gap - ReserveLeaf >= Work.left + Margin;
            SubOpensLeft = (!FitsRight && FitsLeft) || (HasLeaf && !CascadeFitsRight && CascadeFitsLeft);
            int SubX = SubOpensLeft
                ? (MainMenuBounds.left - Gap - SubWidth)
                : (MainMenuBounds.right + Gap);
            SubX = std::clamp(SubX, static_cast<int>(Work.left) + Margin,
                std::max(static_cast<int>(Work.left) + Margin, static_cast<int>(Work.right) - Margin - SubWidth));
            int SubY = std::clamp(static_cast<int>(MainMenuBounds.top) + ActiveRowTop - Pad,
                static_cast<int>(Work.top) + Margin,
                std::max(static_cast<int>(Work.top) + Margin, static_cast<int>(Work.bottom) - Margin - SubHeight));

            if (ToolPane)
            {
                // 虚拟屏设置 / 详细画质与 2 级菜单统一为 Win11 顶层弹出面板，遵循相同的物理屏边界左右自动翻转。
                SubmenuBounds = {SubX, SubY, SubX + SubWidth, SubY + SubHeight};
                SetWindowPos(ToolPane, HWND_TOP, SubX, SubY, SubWidth, SubHeight, SWP_NOACTIVATE);
                if (SubPanel)
                    ShowWindow(SubPanel, SW_HIDE);
                if (LeafPanel)
                    ShowWindow(LeafPanel, SW_HIDE);
                LeafBounds = {};
            }
            else if (ShowSubmenu && SubPanel)
            {
                SubmenuBounds = {SubX, SubY, SubX + SubWidth, SubY + SubHeight};
                SetWindowPos(SubPanel, HWND_TOP, SubX, SubY, SubWidth, SubHeight, SWP_NOACTIVATE | SWP_SHOWWINDOW);

                const int BodyWidth = SubWidth - 2 * Pad;
                const bool ShowTitle = Page == PanelPage::Connection;
                if (ShowTitle)
                {
                    SetWindowTextW(Control(SubmenuTitleId), L"连接详情");
                    PlaceIn(SubPanel, SubmenuTitleId, Pad + Scaled(4), Scaled(4), BodyWidth - Scaled(4), Header - Scaled(4));
                }
                const int Content = ShowTitle ? Header : Pad;
                const int BodyBottom = SubHeight - Pad;
                const int Body = std::max(1, BodyBottom - Content);
                const auto Grid = [&](unsigned First, int Count, int Columns, int Row, int Y)
                {
                    for (int Index = 0; Index < Count; ++Index)
                    {
                        const int Column = Index % Columns;
                        const int Left = Pad + BodyWidth * Column / Columns;
                        const int Right = Pad + BodyWidth * (Column + 1) / Columns;
                        PlaceIn(SubPanel, First + Index, Left, Y + Index / Columns * (Row + RowGap),
                            Right - Left - RowGap, Row);
                    }
                };
                const auto TwoRows = [&](unsigned First, unsigned Second)
                {
                    const int Row = std::max(1, std::min(Scaled(38), (Body - RowGap) / 2));
                    PlaceIn(SubPanel, First, Pad, Content, BodyWidth, Row);
                    PlaceIn(SubPanel, Second, Pad, Content + Row + RowGap, BodyWidth, Row);
                };
                switch (Page)
                {
                case PanelPage::Tools: {
                    const int Row = std::clamp((Body - 4 * RowGap) / 5, 1, Scaled(34));
                    PlaceIn(SubPanel, FilesId, Pad, Content, BodyWidth, Row);
                    PlaceIn(SubPanel, ClipboardId, Pad, Content + (Row + RowGap), BodyWidth, Row);
                    PlaceIn(SubPanel, ScreenshotId, Pad, Content + 2 * (Row + RowGap), BodyWidth, Row);
                    PlaceIn(SubPanel, RecordId, Pad, Content + 3 * (Row + RowGap), BodyWidth, Row);
                    PlaceIn(SubPanel, DetailsId, Pad, Content + 4 * (Row + RowGap), BodyWidth, Row);
                    break;
                }
                case PanelPage::Window:
                    TwoRows(FitId, MaximizeId);
                    break;
                case PanelPage::Peripherals:
                    PlaceIn(SubPanel, TouchId, Pad, Content, BodyWidth, Body);
                    break;
                case PanelPage::Audio:
                    TwoRows(MuteId, VoiceMicId);
                    break;
                case PanelPage::Security:
                    TwoRows(ViewOnlyId, PrivacyBlankId);
                    break;
                case PanelPage::Connection: {
                    const int HeaderHeight = Callbacks.Details && !CanRetry ? CompactHeight + Pad : 0;
                    if (HeaderHeight)
                        PlaceIn(SubPanel, ReportModeId, Pad, Content, Scaled(104), CompactHeight);
                    const int Y = Content + HeaderHeight;
                    if (!ConnectionDetails && !CanRetry)
                    {
                        PlaceIn(SubPanel, ChartId, Pad, Y, BodyWidth, std::max(1, BodyBottom - Y));
                    }
                    else
                    {
                        PlaceIn(SubPanel, ReportId, Pad, Y, BodyWidth, std::max(1, BodyBottom - Y));
                    }
                    break;
                }
                case PanelPage::Displays: {
                    const int Count = static_cast<int>(CanDetach) +
                        static_cast<int>(!!Callbacks.OpenDisplays) + (Callbacks.ScreenResolution ? 3 : 0) +
                        (Callbacks.ScreenScale ? 3 : 0);
                    // 严格自顶向下无重叠布局：即使切换分辨率导致窗口/工作区变紧凑，绝不让显示器列表与分辨率/缩放项互相遮挡
                    const int MinListH = Scaled(36);
                    const int AvailForFooter = std::max(0, Body - MinListH - RowGap);
                    const int Row = Count > 0
                        ? std::min(CompactHeight, std::max(Scaled(22), AvailForFooter / Count - RowGap))
                        : CompactHeight;
                    const int Footer = Count * (Row + RowGap);
                    const int ListH = std::max(Scaled(28), Body - Footer - (Count > 0 ? RowGap : 0));
                    PlaceIn(SubPanel, DisplayListId, Pad, Content, BodyWidth, ListH);
                    int Y = Content + ListH + RowGap;
                    const auto PlaceRow = [&](unsigned Id)
                    {
                        PlaceIn(SubPanel, Id, Pad, Y, BodyWidth, Row);
                        Y += Row + RowGap;
                    };
                    if (Callbacks.ScreenResolution)
                    {
                        PlaceRow(SourceSizeId);
                        PlaceRow(LocalSizeId);
                        PlaceRow(ScreenSizesId);
                    }
                    if (Callbacks.ScreenScale)
                    {
                        PlaceRow(ScaleTitleId);
                        Grid(FirstScaleId, static_cast<int>(ScreenScaleSteps.size()), 3, Row, Y);
                        Y += 2 * (Row + RowGap);
                    }
                    if (CanDetach)
                        PlaceRow(DetachId);
                    if (Callbacks.OpenDisplays)
                        PlaceRow(DisplayOptionsId);
                    break;
                }
                case PanelPage::Presets: {
                    const int Presets = Callbacks.QualityProfile ? 2 : Callbacks.Quality ? 4 : 0;
                    const int Groups = Callbacks.QuickQuality ? 7 : 0;
                    const bool HasTrueColor = static_cast<bool>(Callbacks.TrueColor);
                    const bool HasCustom = Callbacks.Configure && !Callbacks.QuickQuality;
                    const int Count = std::max(1, Presets + Groups + static_cast<int>(HasTrueColor) + static_cast<int>(HasCustom));
                    const int Row = std::clamp((Body - (Count - 1) * RowGap) / Count, 1, Scaled(32));
                    int Y = Content;
                    const auto PlaceRow = [&](unsigned Id)
                    {
                        PlaceIn(SubPanel, Id, Pad, Y, BodyWidth, Row);
                        Y += Row + RowGap;
                    };
                    for (int Index = 0; Index < Presets; ++Index)
                        PlaceRow(FirstQualityId + Index);
                    if (Callbacks.QuickQuality)
                    {
                        PlaceRow(RateTitleId);
                        PlaceRow(FollowRateId);
                        Grid(FirstRateId, static_cast<int>(FrameRates.size()), 4, Row, Y);
                        Y += 2 * (Row + RowGap);
                        PlaceRow(BitrateTitleId);
                        PlaceRow(BitrateSliderId);
                        Grid(FirstBitrateId, static_cast<int>(Bitrates.size()), 3, Row, Y);
                        Y += Row + RowGap;
                    }
                    if (HasTrueColor)
                        PlaceRow(TrueColorId);
                    if (HasCustom)
                        PlaceRow(QualityOptionsId);
                    break;
                }
                default:
                    break;
                }
            }
            else if (SubPanel)
            {
                ShowWindow(SubPanel, SW_HIDE);
                SubmenuBounds = {};
            }

            // 3 级菜单（LeafPanel）：与 1/2 级同时共存，跟随展开方向并在物理屏边界自动左右翻转
            const bool ShowLeaf = ShowSubmenu && LeafPage != PanelPage::Menu && LeafPanel != nullptr;
            if (ShowLeaf)
            {
                const int LeafWidth = Scaled(LeafPage == PanelPage::ScreenSizes ? 228 : 232);
                const int ModeRows = static_cast<int>(std::clamp<std::size_t>(SortedModes.size(), 1, 9));
                const int LeafPrefH = LeafPage == PanelPage::ScreenSizes
                    ? (16 + ModeRows * 34)
                    : LeafPage == PanelPage::Touch ? 88
                                                   : 154;
                const int LeafHeight = std::min(MaxH, Scaled(LeafPrefH));
                const bool RightFits = SubmenuBounds.right + Gap + LeafWidth <= Work.right - Margin;
                const bool LeftFits = SubmenuBounds.left - Gap - LeafWidth >= Work.left + Margin;
                if (!RightFits && !LeftFits)
                {
                    // 全屏或窄屏下左右均紧贴边缘时，平移 2 级子菜单腾出空间，避免 3 级菜单重叠遮挡
                    const int RightRoom = static_cast<int>(Work.right) - Margin - SubmenuBounds.right;
                    const int LeftRoom = SubmenuBounds.left - (static_cast<int>(Work.left) + Margin);
                    LeafOpensLeft = LeftRoom > RightRoom;
                    const int SubW = SubmenuBounds.right - SubmenuBounds.left;
                    const int SubH = SubmenuBounds.bottom - SubmenuBounds.top;
                    if (!LeafOpensLeft)
                    {
                        const int NewSubX = std::max(static_cast<int>(Work.left) + Margin,
                            static_cast<int>(Work.right) - Margin - LeafWidth - Gap - SubW);
                        SubmenuBounds.left = NewSubX;
                        SubmenuBounds.right = NewSubX + SubW;
                        SetWindowPos(SubPanel, HWND_TOP, NewSubX, SubmenuBounds.top, SubW, SubH,
                            SWP_NOACTIVATE | SWP_SHOWWINDOW);
                    }
                    else
                    {
                        const int NewSubX = std::min(static_cast<int>(Work.right) - Margin - SubW,
                            static_cast<int>(Work.left) + Margin + LeafWidth + Gap);
                        SubmenuBounds.left = NewSubX;
                        SubmenuBounds.right = NewSubX + SubW;
                        SetWindowPos(SubPanel, HWND_TOP, NewSubX, SubmenuBounds.top, SubW, SubH,
                            SWP_NOACTIVATE | SWP_SHOWWINDOW);
                    }
                }
                else
                {
                    LeafOpensLeft = SubOpensLeft ? LeftFits : (!RightFits && LeftFits);
                }
                int LeafX = 0;
                if (LeafOpensLeft)
                {
                    if (!SubOpensLeft && MainMenuBounds.left - Gap - LeafWidth >= Work.left + Margin)
                        LeafX = MainMenuBounds.left - Gap - LeafWidth;
                    else
                        LeafX = SubmenuBounds.left - Gap - LeafWidth;
                }
                else
                {
                    LeafX = SubmenuBounds.right + Gap;
                }
                LeafX = std::clamp(LeafX, static_cast<int>(Work.left) + Margin,
                    std::max(static_cast<int>(Work.left) + Margin, static_cast<int>(Work.right) - Margin - LeafWidth));
                int AnchorY = SubmenuBounds.top;
                if (const auto Trigger = Control(LeafAction(LeafPage)); Trigger && IsWindowVisible(Trigger))
                {
                    RECT Tr{};
                    if (GetWindowRect(Trigger, &Tr))
                        AnchorY = Tr.top - Pad;
                }
                const int LeafY = std::clamp(AnchorY, static_cast<int>(Work.top) + Margin,
                    std::max(static_cast<int>(Work.top) + Margin, static_cast<int>(Work.bottom) - Margin - LeafHeight));
                LeafBounds = {LeafX, LeafY, LeafX + LeafWidth, LeafY + LeafHeight};
                SetWindowPos(LeafPanel, HWND_TOP, LeafX, LeafY, LeafWidth, LeafHeight, SWP_NOACTIVATE | SWP_SHOWWINDOW);

                const int LeafBodyW = LeafWidth - 2 * Pad;
                const int LeafBodyH = std::max(1, LeafHeight - 2 * Pad);
                if (LeafPage == PanelPage::ScreenSizes && ModeScrollView)
                {
                    if (ModeListId < Visible.size())
                        Visible.set(ModeListId);
                    MoveWindow(ModeScrollView, Pad, Pad, LeafBodyW, LeafBodyH, TRUE);
                    ShowWindow(ModeScrollView, SW_SHOWNA);
                    ClampModeScroll();
                    InvalidateRect(ModeScrollView, nullptr, FALSE);
                }
                else if (LeafPage == PanelPage::Touch)
                {
                    const int Row = std::max(1, std::min(Scaled(36), (LeafBodyH - RowGap) / 2));
                    PlaceIn(LeafPanel, TouchDirectId, Pad, Pad, LeafBodyW, Row);
                    PlaceIn(LeafPanel, TouchpadId, Pad, Pad + Row + RowGap, LeafBodyW, Row);
                }
                else if (LeafPage == PanelPage::Clipboard)
                {
                    const int NoteH = Scaled(26);
                    const int Row = std::max(1, std::min(Scaled(36), (LeafBodyH - NoteH - 3 * RowGap) / 3));
                    PlaceIn(LeafPanel, ChoiceNoteId, Pad, Pad, LeafBodyW, NoteH);
                    PlaceIn(LeafPanel, ClipboardSendId, Pad, Pad + NoteH + RowGap, LeafBodyW, Row);
                    PlaceIn(LeafPanel, ClipboardReadId, Pad, Pad + NoteH + Row + 2 * RowGap, LeafBodyW, Row);
                    PlaceIn(LeafPanel, ClipboardSyncId, Pad, Pad + NoteH + 2 * Row + 3 * RowGap, LeafBodyW, Row);
                }
            }
            else if (LeafPanel)
            {
                ShowWindow(LeafPanel, SW_HIDE);
                LeafBounds = {};
            }

            const auto HideUnused = [&](HWND Container)
            {
                if (!Container)
                    return;
                for (auto Child = GetWindow(Container, GW_CHILD); Child; Child = GetWindow(Child, GW_HWNDNEXT))
                {
                    const auto ChildId = static_cast<unsigned>(GetDlgCtrlID(Child));
                    if (ChildId >= Visible.size() || !Visible.test(ChildId))
                        ShowWindow(Child, SW_HIDE);
                }
            };
            HideUnused(Panel);
            HideUnused(SubPanel);
            HideUnused(LeafPanel);
            RedrawWindow(Panel, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
            if (ShowSubmenu && SubPanel)
                RedrawWindow(SubPanel, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
            if (ShowLeaf && LeafPanel)
                RedrawWindow(LeafPanel, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        }

        bool LayoutCaption(int Width)
        {
            const int Pad = Scaled(CaptionInset), Height = Scaled(CaptionHeight);
            const int ControlWidth = Scaled(MenuWidth);
            const int ButtonsWidth = CaptionButtonsWidth();
            const int DockLeft =
                Fullscreen ? (Width - ControlWidth) / 2 : Width - ButtonsWidth - Pad - ControlWidth;
            if (!Fullscreen || DockVisible || PanelOpen || CanRetry)
            {
                SetWindowPos(MenuButton, HWND_TOP, DockLeft, Scaled(MenuTop), ControlWidth,
                    Scaled(MenuHeight), SWP_NOACTIVATE | SWP_SHOWWINDOW);
            }
            else
            {
                ShowWindow(MenuButton, SW_HIDE);
            }

            const int ButtonWidth = Scaled(CaptionButtonWidth);
            int ButtonLeft = Width - ButtonsWidth;
            for (const auto Button : CaptionButtons)
            {
                if (ButtonsWidth)
                {
                    MoveWindow(Button, ButtonLeft, 0, ButtonWidth, Height, TRUE);
                    ShowWindow(Button, SW_SHOWNA);
                    ButtonLeft += ButtonWidth;
                }
                else
                    ShowWindow(Button, SW_HIDE);
            }
            if (ButtonsWidth)
                SetWindowTextW(CaptionButtons[1], IsZoomed(Window) ? L"还原窗口" : L"最大化");

            if (Fullscreen)
            {
                TabBounds = {};
                ShowWindow(Status, SW_HIDE);
                if (MetricsLabel)
                    ShowWindow(MetricsLabel, SW_HIDE);
                for (const auto Tab : TabButtons)
                    ShowWindow(Tab, SW_HIDE);
                ShowWindow(NewDisplay, SW_HIDE);
                return false;
            }

            // 紧凑单行顶栏：[● 时间] [主显示器] [+] ... [帧率 · 延迟 · 速度 · 编码] [控制中心] [─ ▢ ×]
            const int StatusW = std::min(std::max(1, DockLeft - 2 * Pad), Scaled(Ready ? 84 : 132));
            MoveWindow(Status, Pad, 0, StatusW, Height, TRUE);
            ShowWindow(Status, SW_SHOWNA);

            const int Gap = Scaled(4);
            const int TabH = Scaled(MenuHeight);
            const int TabTop = Scaled(MenuTop);
            int CursorX = Pad + StatusW + Scaled(6);
            const int TabsStartX = CursorX;
            const bool ShowTabs = Ready && (!Displays.empty() || Callbacks.CreateExtendedDisplay || Callbacks.OpenDisplays);
            const int Count = static_cast<int>(Displays.size());
            const bool HasExtendVirtual = std::ranges::any_of(Displays,
                [](const DisplayMode& D) { return D.IsVirtual && !D.Primary; });
            const bool ShowAddButton = !HasExtendVirtual &&
                static_cast<bool>(Callbacks.CreateExtendedDisplay || Callbacks.OpenDisplays);
            const int AddW = ShowAddButton ? Scaled(26) : 0;
            const int MaxTabsRight = DockLeft - Scaled(10);
            int VisibleTabRight = TabsStartX;
            for (int Index = 0; Index < static_cast<int>(TabButtons.size()); ++Index)
            {
                const auto Target = TabButtons[Index];
                if (!ShowTabs || Index >= Count)
                {
                    ShowWindow(Target, SW_HIDE);
                    continue;
                }
                const auto Name = DisplayName(Displays[Index]);
                SetWindowTextW(Target, Name.c_str());
                const bool ClosableVirtual =
                    Displays[Index].IsVirtual && !Displays[Index].Primary && Callbacks.RemoveExtendedDisplay;
                const int TabW = Scaled(Name.size() <= 4 ? 72 : 86) + (ClosableVirtual ? Scaled(20) : 0);
                if (CursorX + TabW + AddW > MaxTabsRight)
                {
                    ShowWindow(Target, SW_HIDE);
                    continue;
                }
                SetWindowPos(Target, HWND_TOP, CursorX, TabTop, TabW, TabH, SWP_NOACTIVATE | SWP_SHOWWINDOW);
                CursorX += TabW + Gap;
                VisibleTabRight = CursorX;
            }
            TabBounds = VisibleTabRight > TabsStartX
                ? RECT{TabsStartX, TabTop, VisibleTabRight, TabTop + TabH}
                : RECT{};
            if (ShowTabs && ShowAddButton && CursorX + AddW <= MaxTabsRight)
            {
                EnableWindow(NewDisplay, Ready);
                SetWindowPos(NewDisplay, HWND_TOP, CursorX, TabTop, AddW, TabH, SWP_NOACTIVATE | SWP_SHOWWINDOW);
                CursorX += AddW + Gap;
            }
            else
            {
                ShowWindow(NewDisplay, SW_HIDE);
            }

            if (MetricsLabel)
            {
                const int MetricsLeft = CursorX + Scaled(4);
                const int MetricsRight = DockLeft - Scaled(10);
                if (Ready && MetricsRight - MetricsLeft >= Scaled(96))
                {
                    MoveWindow(MetricsLabel, MetricsLeft, 0, MetricsRight - MetricsLeft, Height, TRUE);
                    ShowWindow(MetricsLabel, SW_SHOWNA);
                }
                else
                {
                    ShowWindow(MetricsLabel, SW_HIDE);
                }
            }
            return !InputCovered && !Fullscreen;
        }

        void DrawCaptionStatus(const DRAWITEMSTRUCT& Item) const
        {
            const int W = Item.rcItem.right - Item.rcItem.left;
            const int H = Item.rcItem.bottom - Item.rcItem.top;
            detail::GlassSurface Glass(Item.hDC, W, H, MicaActive, Colors.Chrome);
            const float Radius = Scaled(7) * 0.5f;
            const float Cy = H * 0.5f;
            const auto DotColor = CanRetry ? Colors.Danger
                : Ready                    ? (DarkTheme ? RGB(92, 207, 165) : RGB(15, 138, 95))
                                           : Colors.Muted;
            Glass.FillCircle(Radius + 1.0f, Cy, Radius, DotColor);
            RECT TextRect{static_cast<LONG>(Radius * 2.0f) + Scaled(7), 0, W, H};
            wchar_t Text[40]{};
            GetWindowTextW(Status, Text, static_cast<int>(std::size(Text)));
            Glass.RenderText(Window, CaptionFont ? CaptionFont : Font, Text, TextRect, Colors.Muted,
                DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
            Glass.BlitTo(Item.hDC, Item.rcItem.left, Item.rcItem.top);
        }

        void DrawCaptionMetrics(const DRAWITEMSTRUCT& Item) const
        {
            const int W = Item.rcItem.right - Item.rcItem.left;
            const int H = Item.rcItem.bottom - Item.rcItem.top;
            detail::GlassSurface Glass(Item.hDC, W, H, MicaActive, Colors.Chrome);
            if (!CachedTelemetry.empty())
            {
                RECT TextRect{0, 0, W, H};
                Glass.RenderText(Window, SmallFont ? SmallFont : CaptionFont, CachedTelemetry.c_str(),
                    TextRect, Colors.Muted, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_END_ELLIPSIS | DT_NOPREFIX);
            }
            Glass.BlitTo(Item.hDC, Item.rcItem.left, Item.rcItem.top);
        }

        void DrawNotice(const DRAWITEMSTRUCT& Item) const
        {
            const auto Dc = Item.hDC;
            const auto Saved = SaveDC(Dc);
            detail::Fill(Dc, Item.rcItem, InputCovered ? Colors.DangerFill : Colors.Canvas);
            SetDCBrushColor(Dc, Colors.Edge);
            FrameRect(Dc, &Item.rcItem, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            if (Font)
                SelectObject(Dc, Font);
            SetTextColor(Dc, InputCovered ? Colors.Danger : Colors.Text);
            SetBkMode(Dc, TRANSPARENT);
            auto Text = Item.rcItem;
            InflateRect(&Text, -Scaled(6), -Scaled(6));
            DrawTextW(Dc, LastStatus.c_str(), -1, &Text, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
            RestoreDC(Dc, Saved);
        }

        void DrawTransitionStill(const DRAWITEMSTRUCT& Item) const
        {
            const int W = std::max<int>(1, Item.rcItem.right - Item.rcItem.left);
            const int H = std::max<int>(1, Item.rcItem.bottom - Item.rcItem.top);
            // 双缓冲绘制过渡定格画面，彻底消除切换瞬间先刷黑再贴图的闪烁
            HDC MemDc = CreateCompatibleDC(Item.hDC);
            HBITMAP MemBmp = MemDc ? CreateCompatibleBitmap(Item.hDC, W, H) : nullptr;
            if (MemDc && MemBmp)
            {
                const auto OldBmp = SelectObject(MemDc, MemBmp);
                RECT LocalRc{0, 0, W, H};
                FillRect(MemDc, &LocalRc, reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
                if (TransitionStill)
                {
                    const auto& Still = *TransitionStill;
                    const auto Target = FitVideo({0, 0, W, H}, Still.Width, Still.Height);
                    BITMAPINFO Bitmap{};
                    Bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                    Bitmap.bmiHeader.biWidth = static_cast<LONG>(Still.Width);
                    Bitmap.bmiHeader.biHeight = -static_cast<LONG>(Still.Height);
                    Bitmap.bmiHeader.biPlanes = 1;
                    Bitmap.bmiHeader.biBitCount = 32;
                    Bitmap.bmiHeader.biCompression = BI_RGB;
                    const auto Mode = SetStretchBltMode(MemDc, HALFTONE);
                    StretchDIBits(MemDc, Target.X, Target.Y, Target.Width, Target.Height, 0, 0,
                        Still.Width, Still.Height, Still.Pixels.data(), &Bitmap, DIB_RGB_COLORS, SRCCOPY);
                    if (Mode)
                        SetStretchBltMode(MemDc, Mode);
                }
                BitBlt(Item.hDC, Item.rcItem.left, Item.rcItem.top, W, H, MemDc, 0, 0, SRCCOPY);
                SelectObject(MemDc, OldBmp);
                DeleteObject(MemBmp);
                DeleteDC(MemDc);
                return;
            }
            if (MemDc) DeleteDC(MemDc);
            if (MemBmp) DeleteObject(MemBmp);
            FillRect(Item.hDC, &Item.rcItem, reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        }

        void SyncHiddenEmbeddedRendererSizes()
        {
            if (!Surface)
                return;
            RECT Area{};
            GetClientRect(Surface, &Area);
            const int W = std::max<int>(1, Area.right);
            const int H = std::max<int>(1, Area.bottom);
            for (const auto& [DispId, Child] : EmbeddedRenderers)
            {
                if (!Child || DispId == ActiveEmbeddedDisplay)
                    continue;
                RECT ChildRc{};
                GetClientRect(Child, &ChildRc);
                if (ChildRc.right != W || ChildRc.bottom != H)
                {
                    SetWindowPos(Child, nullptr, 0, 0, W, H,
                        SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
                }
            }
            if (ActiveEmbeddedDisplay != 0 && Renderer)
            {
                RECT RenRc{};
                GetClientRect(Renderer, &RenRc);
                if (RenRc.right != W || RenRc.bottom != H)
                {
                    SetWindowPos(Renderer, nullptr, 0, 0, W, H,
                        SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
                }
            }
        }

        void Layout()
        {
            RECT Area{};
            GetClientRect(Window, &Area);
            const int Width = Area.right, Bottom = Area.bottom;
            if (!Width || !Bottom)
                return;
            const int Pad = Scaled(12), Gap = Scaled(6);
            LayoutTabs(Width);
            const int Toolbar = Fullscreen ? 0 : TabsVisible() ? TabBounds.bottom : Scaled(CaptionHeight);
            const bool CaptionShowsStatus = LayoutCaption(Width);

            const RECT Video{0, Toolbar, Width, std::max(Toolbar, Bottom)};
            if (!EqualRect(&StageBounds, &Video))
            {
                if (Touch.Active() || Captured.any())
                    Release();
                StageBounds = Video;
                const int VidH = Video.bottom - Video.top;
                SetWindowPos(Surface, nullptr, 0, Video.top, Width, VidH,
                    SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
                // 拖拽缩放期间仅同步缩放当前可见渲染面，隐藏的并行副屏延迟至 WM_EXITSIZEMOVE 或切入时缩放，消除多路 DXGI ResizeBuffers 卡顿
                HWND ActiveRender = Renderer;
                if (ActiveEmbeddedDisplay != 0)
                {
                    if (const auto It = EmbeddedRenderers.find(ActiveEmbeddedDisplay);
                        It != EmbeddedRenderers.end() && It->second)
                    {
                        ActiveRender = It->second;
                    }
                }
                if (ActiveRender)
                {
                    SetWindowPos(ActiveRender, nullptr, 0, 0, Width, VidH,
                        SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
                }
            }
            ShowWindow(Surface, CanRetry ? SW_HIDE : SW_SHOWNA);
            if (TransitionStill && !CanRetry)
            {
                SetWindowPos(TransitionCover, HWND_TOP, 0, Video.top, Width, Video.bottom - Video.top,
                    SWP_NOACTIVATE | SWP_SHOWWINDOW);
                InvalidateRect(TransitionCover, nullptr, FALSE);
            }
            else
                ShowWindow(TransitionCover, SW_HIDE);
            ShowWindow(Retry, CanRetry ? SW_SHOWNA : SW_HIDE);
            const bool InputNotice = Ready && InputCovered && !CaptionShowsStatus;
            const bool ShowNotice = CanRetry || (!Ready && Fullscreen) || InputNotice;
            ShowWindow(Notice, ShowNotice ? SW_SHOWNA : SW_HIDE);
            if (ShowNotice)
            {
                const int NoteWidth = std::clamp(Width - 2 * Pad, 1, Scaled(520));
                const int Space = Video.bottom - Video.top;
                const int RetryHeight = CanRetry ? Scaled(36) : 0;
                const int Height =
                    std::min(WrappedHeight(LastStatus, NoteWidth - 2 * Gap, InputNotice ? 2 : 12) + 2 * Gap,
                        std::max(0, Space - RetryHeight - 3 * Gap));
                const int Top = InputNotice
                    ? std::max(Video.top, Video.bottom - Height - Pad)
                    : Video.top + std::max(0, (Space - Height - Gap - RetryHeight) / 2);
                SetWindowPos(Notice, HWND_TOP, (Width - NoteWidth) / 2, Top, NoteWidth, Height,
                    SWP_NOACTIVATE);
                if (CanRetry)
                    SetWindowPos(Retry, HWND_TOP, (Width - Scaled(120)) / 2, Top + Height + Gap, Scaled(120),
                        RetryHeight, SWP_NOACTIVATE);
            }
            LayoutPanel();
            if (Toolbar > 0)
            {
                RECT BarRc{0, 0, Width, Toolbar};
                InvalidateRect(Window, &BarRc, TRUE);
            }
            if (CanRetry)
                InvalidateRect(Window, &StageBounds, TRUE);
        }

        void ApplyFont()
        {
            const auto Make = [this](int Size, int Weight, const wchar_t* Face)
            {
                return CreateFontW(-Scaled(Size), 0, 0, 0, Weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                    OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, Face);
            };
            // 1/2/3 级菜单与顶栏统一使用中等字重（FW_MEDIUM），显眼清晰、不偏细也不臃肿
            const auto Replacement = Make(14, FW_MEDIUM, L"Microsoft YaHei UI");
            if (!Replacement)
                return;
            const auto Caption = Make(13, FW_MEDIUM, L"Segoe UI");
            const auto Small = Make(12, FW_MEDIUM, L"Microsoft YaHei UI");
            const auto Heading = Make(15, FW_SEMIBOLD, L"Microsoft YaHei UI");
            const auto Glyphs = Make(14, FW_NORMAL, L"Segoe Fluent Icons");
            for (auto Target : {Status, MetricsLabel, MenuButton, Retry, Notice})
                if (Target)
                    SendMessageW(Target, WM_SETFONT, reinterpret_cast<WPARAM>(Replacement), TRUE);
            const auto ApplyPopupFonts = [&](HWND Container)
            {
                if (!Container)
                    return;
                for (auto Child = GetWindow(Container, GW_CHILD); Child; Child = GetWindow(Child, GW_HWNDNEXT))
                {
                    const int Id = GetDlgCtrlID(Child);
                    const auto Use = Id == SubmenuTitleId && Heading ? Heading : Replacement;
                    SendMessageW(Child, WM_SETFONT, reinterpret_cast<WPARAM>(Use), TRUE);
                }
            };
            ApplyPopupFonts(Panel);
            ApplyPopupFonts(SubPanel);
            ApplyPopupFonts(LeafPanel);
            SendMessageW(Report, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                MAKELPARAM(Scaled(7), Scaled(7)));
            SendMessageW(Control(DisplayListId), LB_SETITEMHEIGHT, 0, Scaled(40));
            const int Tab = 53;
            SendMessageW(Report, EM_SETTABSTOPS, 1, reinterpret_cast<LPARAM>(&Tab));
            if (Font)
                DeleteObject(Font);
            if (CaptionFont)
                DeleteObject(CaptionFont);
            if (SmallFont)
                DeleteObject(SmallFont);
            if (HeadingFont)
                DeleteObject(HeadingFont);
            if (IconFont)
                DeleteObject(IconFont);
            Font = Replacement;
            CaptionFont = Caption;
            SmallFont = Small;
            HeadingFont = Heading;
            IconFont = Glyphs;
        }

        void ApplyTheme()
        {
            const bool Contrast = detail::HighContrast();
            Colors = detail::SelectSessionPalette(DarkTheme, Contrast);
            if (!Window)
                return;
            const BOOL Dark = DarkTheme && !Contrast;
            const bool UseCaption = !Contrast;
            const bool UseMica = UseCaption && !Fullscreen && detail::SystemTransparencyEnabled();
            const bool FrameChanged = (std::exchange(IntegratedFrame, UseCaption) != UseCaption) ||
                (std::exchange(MicaActive, UseMica) != UseMica);
            ApplyCaptionFrame();
            if (FrameChanged)
            {
                SetWindowPos(Window, nullptr, 0, 0, 0, 0,
                    SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                UpdateCaptionText();
            }
            const auto Setting = [this](DWMWINDOWATTRIBUTE Attribute, COLORREF Color)
            { DwmSetWindowAttribute(Window, Attribute, &Color, sizeof(Color)); };
            DwmSetWindowAttribute(Window, DWMWA_USE_IMMERSIVE_DARK_MODE, &Dark, sizeof(Dark));
            const DWORD CornerPref = Fullscreen ? 1u /* DWMWCP_DONOTROUND */ : 2u /* DWMWCP_ROUND */;
            DwmSetWindowAttribute(Window, static_cast<DWMWINDOWATTRIBUTE>(33), &CornerPref, sizeof(CornerPref));
            // 开启 Win11 设置→个性化→颜色→透明效果时，为远控窗体启用原生 Win11 系统 Acrylic 透明材质
            // （DWMSBT_TRANSIENTWINDOW），真实模糊透出后方窗口与桌面；关闭系统透明效果时自动退回纯实底。
            // 1/2/3 级菜单及虚拟屏设置面板统一保持实底 Win11 弹出层，不叠加透明。
            const DWORD Backdrop = MicaActive ? 3u /* DWMSBT_TRANSIENTWINDOW */ : 1u /* DWMSBT_NONE */;
            DwmSetWindowAttribute(Window, static_cast<DWMWINDOWATTRIBUTE>(38), &Backdrop, sizeof(Backdrop));
            Setting(DWMWA_CAPTION_COLOR,
                Contrast || MicaActive ? DWMWA_COLOR_DEFAULT : Colors.Chrome);
            Setting(DWMWA_TEXT_COLOR, Contrast ? DWMWA_COLOR_DEFAULT : Colors.Text);
            Setting(DWMWA_BORDER_COLOR, Contrast ? DWMWA_COLOR_DEFAULT : Colors.Edge);
            // 1/2/3 级弹出菜单与虚拟屏设置面板统一采用实底 Win11 材质、统一圆角与边框（不使用透明材质）
            for (HWND Popup : {Panel, SubPanel, LeafPanel, ToolPane})
            {
                detail::ApplyWin11PopupMaterial(Popup, Dark != FALSE, false, Colors.Edge);
                if (Popup && IsWindowVisible(Popup))
                    RedrawWindow(Popup, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
            }
            RedrawWindow(Window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        }

        wchar_t ButtonGlyph(unsigned Id) const
        {
            switch (Id)
            {
            case CaptionMinId:
                return L'\ue921';
            case CaptionMaxId:
                return IsZoomed(Window) ? L'\ue923' : L'\ue922';
            case CaptionCloseId:
                return L'\ue8bb';
            case SessionMenuId:
                return L'\ue713'; // Settings
            case ToolsId:
                return L'\ue712';
            case WindowId:
                return L'\ue737';
            case SecurityId:
                return L'\ue72e'; // Lock (unified outline stroke)
            case PeripheralsId:
                return L'\ue88e';
            case NewDisplayId:
                return L'\ue710';
            case PanelBackId:
                return L'\ue72b'; // Back
            case FullscreenId:
                return Fullscreen ? L'\ue73f' : L'\ue740';
            case DisconnectId:
                return L'\ue7e8'; // PowerButton (clear exit glyph)
            case QualityId:
                return L'\ue714'; // Video
            case DisplayId:
                return L'\ue7f4'; // TV monitor
            case AudioId:
                return AudioMuted ? L'\ue74f' : L'\ue767';
            case ClipboardId:
                return L'\ue8c8'; // Copy
            case FilesId:
                return L'\ue8b7';
            case TouchId:
                return L'\ue815';
            case DetailsId:
                return L'\ue946'; // Info
            case PrivacyBlankId:
                return L'\ued1a'; // Hide/Privacy screen
            case ScreenshotId:
                return L'\ue722'; // Camera
            case RecordId:
                return Recording ? L'\ue71a' : L'\ue7c8'; // Stop / Record dot
            case TrueColorId:
                return L'\ue790'; // Color palette
            default:
                return 0;
            }
        }

        std::wstring DisplayName(const DisplayMode& Mode) const
        {
            if (Mode.IsVirtual)
                return Mode.Primary ? L"虚拟主显示器" : L"虚拟屏 " + std::to_wstring(Mode.Id);
            if (Mode.Primary)
                return L"主显示器";
            return L"显示器 " + std::to_wstring(&Mode - Displays.data() + 1);
        }

        bool IsCurrentDisplay(const DisplayMode& Mode) const
        {
            const unsigned VisibleDisplay = ActiveEmbeddedDisplay ? ActiveEmbeddedDisplay : Display;
            return Mode.Id == VisibleDisplay || (!VisibleDisplay && Mode.Primary);
        }

        void DrawDisplay(const DRAWITEMSTRUCT& Item) const
        {
            const auto Mode =
                std::ranges::find(Displays, static_cast<unsigned>(Item.itemData), &DisplayMode::Id);
            const auto Dc = Item.hDC;
            const auto Saved = SaveDC(Dc);
            auto Bounds = Item.rcItem;
            detail::Fill(Dc, Bounds, Colors.Field);
            if (Mode != Displays.end() && Item.itemID != static_cast<UINT>(-1))
            {
                const bool Selected = (Item.itemState & ODS_SELECTED) != 0;
                const auto Background = Selected ? Colors.Selection : Colors.Canvas;
                Bounds.bottom -= Scaled(4);
                detail::RoundedBox(Dc, Bounds, Scaled(7), Background,
                    (Item.itemState & ODS_FOCUS) ? Colors.Accent
                        : Selected               ? Background
                                                 : Colors.Edge);
                if (Font)
                    SelectObject(Dc, Font);
                SetBkMode(Dc, TRANSPARENT);
                SetTextColor(Dc, Selected ? Colors.OnSelection : Colors.Text);
                Bounds.left += Scaled(10);
                Bounds.right -= Scaled(10);
                const auto Label = DisplayName(*Mode) + (IsCurrentDisplay(*Mode) ? L" · 当前" : L"");
                const auto Pixels = std::to_wstring(Mode->Width) + L" × " + std::to_wstring(Mode->Height) +
                    (Mode->Hdr ? L" · HDR" : L"");
                RECT Title = Bounds;
                Title.right = (Bounds.left + Bounds.right) / 2;
                constexpr UINT Flags = DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS;
                DrawTextW(Dc, Label.c_str(), -1, &Title, Flags);
                Bounds.left = Title.right;
                SetTextColor(Dc, Colors.Muted);
                DrawTextW(Dc, Pixels.c_str(), -1, &Bounds, Flags | DT_RIGHT);
            }
            RestoreDC(Dc, Saved);
        }

        bool PopupGlassActive() const noexcept
        {
            // 1/2/3 级菜单固定使用实底 Win11 弹出材质，透明效果仅作用于远控窗体本身
            return false;
        }

        int ModeRowHeight() const noexcept
        {
            return Scaled(34);
        }

        int ModeMaxScroll() const noexcept
        {
            if (!ModeScrollView)
                return 0;
            RECT Client{};
            GetClientRect(ModeScrollView, &Client);
            const int ViewH = std::max(1, static_cast<int>(Client.bottom - Client.top));
            const int TotalH = static_cast<int>(SortedModes.size()) * ModeRowHeight();
            return std::max(0, TotalH - ViewH);
        }

        void ClampModeScroll() noexcept
        {
            ModeScrollY = std::clamp(ModeScrollY, 0, ModeMaxScroll());
        }

        RECT ModeThumbRect(int W, int H) const noexcept
        {
            const int TotalH = static_cast<int>(SortedModes.size()) * ModeRowHeight();
            if (TotalH <= H || H <= 0)
                return {};
            const int TrackPad = Scaled(4);
            const int TrackH = std::max(1, H - 2 * TrackPad);
            const int SafeTrackH = std::max(1, TrackH);
            const int ThumbH = std::clamp(MulDiv(H, SafeTrackH, TotalH), std::min(Scaled(24), SafeTrackH), SafeTrackH);
            const int MaxScroll = std::max(1, TotalH - H);
            const int TopY = TrackPad + MulDiv(ModeScrollY, TrackH - ThumbH, MaxScroll);
            const int BarW = Scaled(ModeScrollbarHover || ModeThumbDragging ? 5 : 4);
            return {W - BarW - Scaled(2), TopY, W - Scaled(2), TopY + ThumbH};
        }

        void PaintModeScroll(HDC TargetDc, int W, int H) const
        {
            const bool Glass = PopupGlassActive();
            detail::GlassSurface Canvas(TargetDc, W, H, Glass, Colors.Field);
            const int RowH = ModeRowHeight();
            const bool HasBar = static_cast<int>(SortedModes.size()) * RowH > H;
            const int ContentW = W - (HasBar ? Scaled(10) : 0);
            for (std::size_t I = 0; I < SortedModes.size(); ++I)
            {
                const int Top = static_cast<int>(I) * RowH - ModeScrollY;
                const int Bottom = Top + RowH;
                if (Bottom <= 0 || Top >= H)
                    continue;
                const auto Size = SortedModes[I];
                const bool Active = Size == SourceSize;
                const bool Hover = static_cast<int>(I) == ModeHoverIdx;
                const bool NativeOrig = ModeOptions && Size == ModeOptions->Original;
                RECT Card{Scaled(2), Top + Scaled(2), ContentW - Scaled(2), Bottom - Scaled(2)};
                if (Active)
                {
                    Canvas.FillRoundRect(Card, static_cast<float>(Scaled(6)),
                        DarkTheme ? RGB(96, 205, 255) : RGB(0, 103, 192), DarkTheme ? 42 : 24);
                    RECT Pill{Card.left + Scaled(2), Card.top + Scaled(7), Card.left + Scaled(5),
                        Card.bottom - Scaled(7)};
                    Canvas.FillRoundRect(Pill, static_cast<float>(Scaled(2)), Colors.Accent, 255);
                }
                else if (Hover)
                {
                    Canvas.FillRoundRect(Card, static_cast<float>(Scaled(6)),
                        DarkTheme ? RGB(255, 255, 255) : RGB(0, 0, 0), DarkTheme ? 26 : 16);
                }
                // 仅保留简洁清晰的「宽 × 高」及当前/原生标识，去掉无用的 2K/16:10 等冗余标签
                const auto Label = SizeLabel(Size);
                RECT TextBox{Card.left + Scaled(12), Card.top, Card.right - Scaled(52), Card.bottom};
                Canvas.RenderText(LeafPanel ? LeafPanel : Window, Font, Label.c_str(), TextBox,
                    Active ? Colors.OnSelection : Colors.Text,
                    DT_VCENTER | DT_SINGLELINE | DT_LEFT | DT_NOPREFIX);
                if (Active || NativeOrig)
                {
                    const wchar_t* Mark = Active ? L"✓ 当前" : L"原生";
                    RECT MarkBox{Card.right - Scaled(54), Card.top, Card.right - Scaled(10), Card.bottom};
                    Canvas.RenderText(LeafPanel ? LeafPanel : Window, SmallFont ? SmallFont : Font, Mark,
                        MarkBox, Active ? Colors.Accent : Colors.Muted,
                        DT_VCENTER | DT_SINGLELINE | DT_RIGHT | DT_NOPREFIX);
                }
            }
            if (HasBar)
            {
                const RECT Thumb = ModeThumbRect(W, H);
                if (Thumb.bottom > Thumb.top)
                {
                    Canvas.FillRoundRect(Thumb, static_cast<float>(Scaled(3)),
                        DarkTheme ? RGB(255, 255, 255) : RGB(0, 0, 0),
                        ModeThumbDragging ? 140 : (ModeScrollbarHover ? 105 : 64));
                }
            }
            Canvas.BlitTo(TargetDc, 0, 0);
        }

        void DrawPopupLabel(const DRAWITEMSTRUCT& Item) const
        {
            const int W = Item.rcItem.right - Item.rcItem.left;
            const int H = Item.rcItem.bottom - Item.rcItem.top;
            const bool Glass = PopupGlassActive();
            detail::GlassSurface Canvas(Item.hDC, W, H, Glass, Colors.Field);
            wchar_t Text[128]{};
            GetWindowTextW(Item.hwndItem, Text, static_cast<int>(std::size(Text)));
            const unsigned Id = static_cast<unsigned>(Item.CtlID);
            const HFONT UseFont = Id == SubmenuTitleId && HeadingFont ? HeadingFont
                : (Id == ChoiceNoteId ? (SmallFont ? SmallFont : Font) : Font);
            const COLORREF Ink = (Id == SubmenuTitleId) ? Colors.Text : Colors.Muted;
            RECT Box{Scaled(8), 0, W - Scaled(8), H};
            Canvas.RenderText(GetParent(Item.hwndItem), UseFont, Text, Box, Ink,
                DT_VCENTER | DT_SINGLELINE | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
            Canvas.BlitTo(Item.hDC, Item.rcItem.left, Item.rcItem.top);
        }

        void DrawScreenMode(const DRAWITEMSTRUCT&) const {}

        std::wstring ButtonDetail(unsigned Id) const
        {
            switch (Id)
            {
            case QualityId:
                return VideoWidth && VideoHeight
                    ? std::to_wstring(VideoWidth) + L" × " + std::to_wstring(VideoHeight)
                    : L"连接后可调整";
            case DisplayId: {
                const auto Screen = std::ranges::find_if(Displays,
                    [this](const DisplayMode& Mode) { return IsCurrentDisplay(Mode); });
                return Screen == Displays.end() ? L"默认显示器" : DisplayName(*Screen);
            }
            case AudioId:
                return !AudioShared ? L"未共享" : AudioMuted ? L"已静音" : L"播放中";
            case SourceSizeId:
                return SizeLabel(ModeOptions ? ModeOptions->Original : SourceSize);
            case LocalSizeId:
                return SizeLabel(LocalScreenSize());
            case ScreenSizesId:
                return ModeOptions ? L"" : L"需被控端授权";
            case FollowRateId:
                return MaxFps ? std::to_wstring(MaxFps) + L" 帧/秒" : L"";
            case FullscreenId:
                return L"F11";
            case ClipboardId:
                return ClipboardSync ? L"自动同步" : L"";
            case TouchId:
                return Trackpad ? L"触控板" : L"直接触控";
            case TouchDirectId:
                return L"点按画面 · 单指拖动";
            case TouchpadId:
                return RelativePointer ? L"单指移动指针 · 双指滚动" : L"需要对端支持相对指针";
            case WindowId:
                return Fullscreen ? L"全屏" : L"窗口";
            case SecurityId:
                return ViewOnly ? L"仅观看" : L"可操作";
            case FirstQualityId:
                return Callbacks.QualityProfile ? L"自动编码" : L"1080p · 60";
            case FirstQualityId + 1:
                return Callbacks.QualityProfile ? L"H.264" : L"45 Mbps";
            case FirstQualityId + 2:
                return L"720p · 30";
            case FirstQualityId + 3:
                return L"H.264";
            default:
                return {};
            }
        }

        bool DrawButton(const DRAWITEMSTRUCT& Item) const
        {
            if (Item.CtlType != ODT_BUTTON)
                return false;
            const auto Id = Item.CtlID;
            // 键盘焦点可见：鼠标点击不闪蓝色焦点框，Tab 键盘导航清晰显示焦点环
            const bool Focused = (Item.itemState & ODS_FOCUS) != 0 && (Item.itemState & ODS_NOFOCUSRECT) == 0;
            const bool Enabled = (Item.itemState & ODS_DISABLED) == 0;
            const bool FrameButton = Id >= CaptionMinId && Id <= CaptionCloseId;
            const bool Hot = Enabled &&
                ((Item.itemState & ODS_SELECTED) || HoveredButton == Item.hwndItem ||
                    CaptionButton(CaptionHover) == Item.hwndItem);
            const bool Exit = Id == DisconnectId;
            const bool Danger = Exit || (Id == CaptionCloseId && Hot);
            const bool Primary = Id == RetryId || Id == DisplayApplyId;
            const bool Dock = Id == SessionMenuId;
            const bool IsTab = Id >= FirstTabId && Id < NewDisplayId;
            const auto TabIndex = IsTab ? Id - FirstTabId : MaxSessionDisplays;
            const bool ActiveTab = TabIndex < Displays.size() && IsCurrentDisplay(Displays[TabIndex]);
            const bool DetachedTab = TabIndex < Displays.size() &&
                std::ranges::find(DetachedDisplays, Displays[TabIndex].Id) != DetachedDisplays.end();
            const bool RateCell = Id >= FirstRateId && Id < FirstBitrateId;
            const bool BitrateCell = Id >= FirstBitrateId && Id <= LastQualityId;
            const bool ScaleCell = Id >= FirstScaleId && Id - FirstScaleId < ScreenScaleSteps.size();
            const bool ChosenRate = (RateCell && FrameRates[Id - FirstRateId] == ConfiguredFps) ||
                (Id == FollowRateId && !ConfiguredFps);
            const bool ChosenBitrate = Id >= FirstBitrateId && Id <= LastQualityId &&
                Bitrates[Id - FirstBitrateId] == ConfiguredKbps;
            const bool ChosenScale =
                ScaleCell && ScaleOptions && ScreenScaleSteps[Id - FirstScaleId] == ScaleOptions->Current;
            const bool InPopup = IsMenuPopup(GetParent(Item.hwndItem));
            const bool Selected = ChosenRate || ChosenBitrate || ChosenScale ||
                (PanelOpen && (Dock || Id == MenuAction(Page) || Id == LeafAction(LeafPage))) ||
                (Id == TouchDirectId && !Trackpad) || (Id == TouchpadId && Trackpad) || ActiveTab ||
                (Id == PrivacyBlankId && PrivacyBlank) || (Id == RecordId && Recording) ||
                (Id == TrueColorId && TrueColor) || (Id == VoiceMicId && VoiceUplinkActive) ||
                (Callbacks.QualityProfile &&
                    ((Id == FirstQualityId && Quality == QualityMode::Performance) ||
                        (Id == FirstQualityId + 1 && Quality == QualityMode::Compatibility)));
            const bool IconOnly = Id == PanelBackId || FrameButton || Id == NewDisplayId;
            const bool Accent = Primary && Enabled && !Hot;
            const bool CommandRow = InPopup && !IconOnly && !Primary;
            if (InPopup && !IconOnly)
            {
                // 1/2/3 级弹出菜单按钮统一使用 GlassSurface 合成绘制，保证 Win11 Acrylic 材质、圆角与中等字重完全一致
                const int W = Item.rcItem.right - Item.rcItem.left;
                const int H = Item.rcItem.bottom - Item.rcItem.top;
                const bool Glass = PopupGlassActive();
                detail::GlassSurface Canvas(Item.hDC, W, H, Glass, Colors.Field);
                RECT Card{0, 0, W, H};
                const bool PillCell = RateCell || BitrateCell || ScaleCell;
                if (Danger && Hot)
                {
                    Canvas.FillRoundRect(Card, static_cast<float>(Scaled(6)), RGB(196, 43, 28),
                        DarkTheme ? 56 : 28);
                }
                else if (Selected)
                {
                    Canvas.FillRoundRect(Card, static_cast<float>(Scaled(6)),
                        DarkTheme ? RGB(96, 205, 255) : RGB(0, 103, 192),
                        PillCell ? (DarkTheme ? 64 : 36) : (DarkTheme ? 40 : 22));
                    if (!PillCell)
                    {
                        RECT Pill{Scaled(2), Scaled(7), Scaled(5), H - Scaled(7)};
                        Canvas.FillRoundRect(Pill, static_cast<float>(Scaled(2)), Colors.Accent, 255);
                    }
                }
                else if (Hot && Enabled)
                {
                    Canvas.FillRoundRect(Card, static_cast<float>(Scaled(6)),
                        DarkTheme ? RGB(255, 255, 255) : RGB(0, 0, 0), DarkTheme ? 26 : 16);
                }
                else if (PillCell)
                {
                    Canvas.FillRoundRect(Card, static_cast<float>(Scaled(6)),
                        DarkTheme ? RGB(255, 255, 255) : RGB(0, 0, 0), DarkTheme ? 12 : 8);
                }
                const COLORREF Ink = !Enabled ? Colors.Disabled
                    : Danger                  ? Colors.Danger
                    : Selected                ? Colors.OnSelection
                                              : Colors.Text;
                RECT TextRect{0, 0, W, H};
                if (const wchar_t Glyph = ButtonGlyph(Id); Glyph && IconFont && !PillCell)
                {
                    const wchar_t Mark[2]{Glyph, 0};
                    RECT MarkBox{Scaled(10), 0, Scaled(27), H};
                    Canvas.RenderText(GetParent(Item.hwndItem), IconFont, Mark, MarkBox, Ink,
                        DT_VCENTER | DT_SINGLELINE | DT_CENTER | DT_NOPREFIX);
                    TextRect.left = Scaled(34);
                }
                else
                {
                    TextRect.left = Scaled(PillCell ? 4 : 10);
                }
                TextRect.right = W - Scaled(PillCell ? 4 : 10);

                wchar_t Label[96]{};
                GetWindowTextW(Item.hwndItem, Label, static_cast<int>(std::size(Label)));
                if (RateCell)
                    swprintf_s(Label, L"%u", FrameRates[Id - FirstRateId]);
                const bool OpensMenu = MenuPage(Id) != PanelPage::Menu || LeafMenuPage(Id) != PanelPage::Menu ||
                    Id == QualityOptionsId || Id == DisplayOptionsId || Id == FilesId;
                if (OpensMenu && Enabled && !PillCell)
                {
                    RECT Arrow{TextRect.right - Scaled(12), 0, TextRect.right, H};
                    Canvas.RenderText(GetParent(Item.hwndItem), Font, L"›", Arrow, Colors.Muted,
                        DT_VCENTER | DT_SINGLELINE | DT_CENTER | DT_NOPREFIX);
                    TextRect.right = Arrow.left - Scaled(4);
                }
                const auto Detail = ButtonDetail(Id);
                if (!Detail.empty() && !PillCell)
                {
                    RECT ValBox{std::max(TextRect.left + Scaled(76), TextRect.right - Scaled(116)), 0,
                        TextRect.right, H};
                    Canvas.RenderText(GetParent(Item.hwndItem), SmallFont ? SmallFont : Font, Detail.c_str(),
                        ValBox, Enabled ? Colors.Muted : Colors.Disabled,
                        DT_VCENTER | DT_SINGLELINE | DT_RIGHT | DT_END_ELLIPSIS | DT_NOPREFIX);
                    TextRect.right = ValBox.left - Scaled(6);
                }
                Canvas.RenderText(GetParent(Item.hwndItem), Font, Label, TextRect, Ink,
                    DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX |
                        (PillCell ? DT_CENTER : DT_LEFT));
                Canvas.BlitTo(Item.hDC, Item.rcItem.left, Item.rcItem.top);
                return true;
            }
            const bool InCaptionBar = (Dock || FrameButton || IsTab || Id == NewDisplayId) && !Fullscreen;
            if (InCaptionBar)
            {
                const int W = Item.rcItem.right - Item.rcItem.left;
                const int H = Item.rcItem.bottom - Item.rcItem.top;
                detail::GlassSurface Glass(Item.hDC, W, H, MicaActive, Colors.Chrome);
                const bool ActiveMenu = Dock && PanelOpen;
                const bool TabSelected = IsTab && ActiveTab;
                const bool ShowHover = Hot || ActiveMenu;
                if (FrameButton)
                {
                    if (Hot)
                    {
                        const int PadX = Scaled(4), PadY = Scaled(4);
                        RECT Box{PadX, PadY, std::max(PadX + 1, W - PadX), std::max(PadY + 1, H - PadY)};
                        const float PillRad = static_cast<float>(Scaled(5));
                        if (Id == CaptionCloseId)
                            Glass.FillRoundRect(Box, PillRad, RGB(196, 43, 28), 255);
                        else
                            Glass.FillRoundRect(Box, PillRad, DarkTheme ? RGB(255, 255, 255) : RGB(0, 0, 0),
                                DarkTheme ? 26 : 18);
                    }
                    // 极简小巧的 Win11 细线三键图标（9px 细矢量描边）
                    const COLORREF Stroke = (Id == CaptionCloseId && Hot) ? RGB(255, 255, 255) : Colors.Text;
                    const float Cx = W * 0.5f, Cy = H * 0.5f;
                    const float Half = Scaled(9) * 0.5f;
                    const float Thick = std::max(1.0f, Scaled(10) / 10.0f);
                    if (Id == CaptionMinId)
                    {
                        Glass.StrokeLine(Cx - Half, Cy + 0.5f, Cx + Half, Cy + 0.5f, Thick, Stroke);
                    }
                    else if (Id == CaptionMaxId)
                    {
                        if (IsZoomed(Window))
                        {
                            const float S = Half * 0.85f;
                            const float Off = static_cast<float>(Scaled(2));
                            Glass.StrokeLine(Cx - S, Cy - S + Off, Cx + S - Off, Cy - S + Off, Thick, Stroke);
                            Glass.StrokeLine(Cx + S - Off, Cy - S + Off, Cx + S - Off, Cy + S, Thick, Stroke);
                            Glass.StrokeLine(Cx + S - Off, Cy + S, Cx - S, Cy + S, Thick, Stroke);
                            Glass.StrokeLine(Cx - S, Cy + S, Cx - S, Cy - S + Off, Thick, Stroke);
                            Glass.StrokeLine(Cx - S + Off, Cy - S, Cx + S, Cy - S, Thick, Stroke);
                            Glass.StrokeLine(Cx + S, Cy - S, Cx + S, Cy + S - Off, Thick, Stroke);
                        }
                        else
                        {
                            Glass.StrokeLine(Cx - Half, Cy - Half, Cx + Half, Cy - Half, Thick, Stroke);
                            Glass.StrokeLine(Cx + Half, Cy - Half, Cx + Half, Cy + Half, Thick, Stroke);
                            Glass.StrokeLine(Cx + Half, Cy + Half, Cx - Half, Cy + Half, Thick, Stroke);
                            Glass.StrokeLine(Cx - Half, Cy + Half, Cx - Half, Cy - Half, Thick, Stroke);
                        }
                    }
                    else if (Id == CaptionCloseId)
                    {
                        Glass.StrokeLine(Cx - Half, Cy - Half, Cx + Half, Cy + Half, Thick, Stroke);
                        Glass.StrokeLine(Cx + Half, Cy - Half, Cx - Half, Cy + Half, Thick, Stroke);
                    }
                    Glass.BlitTo(Item.hDC, Item.rcItem.left, Item.rcItem.top);
                    return true;
                }

                // 顶栏按钮（控制中心 / 主显示器 / +）：静止态与窗体底色/透明完全融合，悬停或点击才浮现柔和圆角底板
                if (ShowHover)
                {
                    RECT Pill{0, 0, W, H};
                    const std::uint8_t Alpha = (Item.itemState & ODS_SELECTED) ? (DarkTheme ? 40 : 32)
                                                                               : (DarkTheme ? 26 : 20);
                    Glass.FillRoundRect(Pill, static_cast<float>(Scaled(6)),
                        DarkTheme ? RGB(255, 255, 255) : RGB(0, 0, 0), Alpha);
                }
                else if (TabSelected && Displays.size() > 1)
                {
                    RECT Pill{0, 0, W, H};
                    Glass.FillRoundRect(Pill, static_cast<float>(Scaled(6)),
                        DarkTheme ? RGB(255, 255, 255) : RGB(0, 0, 0), DarkTheme ? 18 : 14);
                }

                const COLORREF LabelInk = !Enabled ? Colors.Disabled : Colors.Text;
                if (Id == NewDisplayId)
                {
                    const float Cx = W * 0.5f, Cy = H * 0.5f, Half = static_cast<float>(Scaled(4));
                    const float Thick = std::max(1.0f, Scaled(10) / 10.0f);
                    Glass.StrokeLine(Cx - Half, Cy, Cx + Half, Cy, Thick, LabelInk);
                    Glass.StrokeLine(Cx, Cy - Half, Cx, Cy + Half, Thick, LabelInk);
                }
                else
                {
                    wchar_t Label[96]{};
                    GetWindowTextW(Item.hwndItem, Label, static_cast<int>(std::size(Label)));
                    RECT TextBox{Scaled(8), 0, W - Scaled(8), H};
                    if (Dock)
                    {
                        const wchar_t Gear[2]{ButtonGlyph(SessionMenuId), 0};
                        RECT GearBox{Scaled(8), 0, Scaled(24), H};
                        Glass.RenderText(Window, IconFont, Gear, GearBox, LabelInk,
                            DT_VCENTER | DT_SINGLELINE | DT_CENTER | DT_NOPREFIX);
                        TextBox.left = Scaled(28);
                        TextBox.right = W - Scaled(6);
                        Glass.RenderText(Window, Font, Label, TextBox, LabelInk,
                            DT_VCENTER | DT_SINGLELINE | DT_LEFT | DT_NOPREFIX);
                    }
                    else
                    {
                        const bool ClosableVirtual = IsTab && TabIndex < Displays.size() &&
                            Displays[TabIndex].IsVirtual && !Displays[TabIndex].Primary &&
                            Callbacks.RemoveExtendedDisplay;
                        if (ClosableVirtual)
                        {
                            TextBox.right = std::max<LONG>(TextBox.left + Scaled(20), W - Scaled(22));
                            const float Xc = static_cast<float>(W - Scaled(11));
                            const float Yc = H * 0.5f;
                            const float R = static_cast<float>(Scaled(3));
                            const float T = std::max(1.0f, Scaled(10) / 10.0f);
                            Glass.StrokeLine(Xc - R, Yc - R, Xc + R, Yc + R, T, Colors.Muted);
                            Glass.StrokeLine(Xc + R, Yc - R, Xc - R, Yc + R, T, Colors.Muted);
                        }
                        const std::wstring Text = DetachedTab ? std::wstring(Label) + L" ↗" : Label;
                        Glass.RenderText(Window, SmallFont ? SmallFont : Font, Text.c_str(), TextBox, LabelInk,
                            DT_VCENTER | DT_SINGLELINE | (ClosableVirtual ? DT_LEFT : DT_CENTER) | DT_END_ELLIPSIS |
                                DT_NOPREFIX);
                    }
                }
                Glass.BlitTo(Item.hDC, Item.rcItem.left, Item.rcItem.top);
                return true;
            }

            const auto Background = Dock || FrameButton || IsTab || Id == NewDisplayId ? Colors.Chrome
                : Id == RetryId                                                        ? Colors.Canvas
                                                                                       : Colors.Field;
            const auto Face = !Enabled || (IconOnly && !Hot) ? Background
                : Danger && !Exit                            ? Colors.DangerFill
                : Accent                                     ? Colors.Accent
                : Selected                                   ? Colors.Selection
                : Hot                                        ? Colors.Hover
                : Dock || IsTab || CommandRow                ? Colors.Field
                                                             : Colors.Canvas;
            const auto Ink = !Enabled ? Colors.Disabled
                : Danger              ? Colors.Danger
                : Accent              ? Colors.OnAccent
                : Selected            ? Colors.OnSelection
                                      : Colors.Text;
            const auto Border = Focused                               ? Colors.Accent
                : Danger || IconOnly || Accent || CommandRow || IsTab ? Face
                                                                      : Colors.Edge;

            const auto Dc = Item.hDC;
            const auto Saved = SaveDC(Dc);
            auto Rect = Item.rcItem;
            detail::Fill(Dc, Rect, Background);
            detail::RoundedBox(Dc, Rect, Scaled(6), Face, Border);
            if (Selected && CommandRow && !RateCell && !BitrateCell && !ScaleCell)
            {
                RECT Indicator{Rect.left + Scaled(2), Rect.top + Scaled(7), Rect.left + Scaled(5),
                    Rect.bottom - Scaled(7)};
                detail::RoundedBox(Dc, Indicator, Scaled(2), Colors.Accent, Colors.Accent);
            }
            SetBkMode(Dc, TRANSPARENT);
            SetTextColor(Dc, Ink);
            constexpr UINT Single = DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX;
            if (const wchar_t Glyph = ButtonGlyph(Id); Glyph && IconFont)
            {
                SelectObject(Dc, IconFont);
                auto Mark = Rect;
                if (!IconOnly)
                {
                    Mark.left += Scaled(10);
                    Mark.right = Mark.left + Scaled(17);
                }
                DrawTextW(Dc, &Glyph, 1, &Mark, Single | DT_CENTER);
                if (IconOnly)
                {
                    RestoreDC(Dc, Saved);
                    return true;
                }
                Rect.left = Mark.right + Scaled(7);
            }
            else
                Rect.left += Scaled(RateCell || BitrateCell || ScaleCell ? 4 : 8);
            Rect.right -= Scaled(RateCell || BitrateCell || ScaleCell ? 4 : 8);

            wchar_t Label[96]{};
            GetWindowTextW(Item.hwndItem, Label, static_cast<int>(std::size(Label)));
            if (RateCell)
                swprintf_s(Label, L"%u", FrameRates[Id - FirstRateId]);
            if (Font)
                SelectObject(Dc, Font);
            const auto Detail = ButtonDetail(Id);
            if (CommandRow)
            {
                const bool OpensMenu = MenuPage(Id) != PanelPage::Menu || Id == ClipboardId ||
                    Id == TouchId || Id == QualityOptionsId || Id == DisplayOptionsId || Id == FilesId ||
                    Id == ScreenSizesId;
                if (OpensMenu && Enabled)
                {
                    auto Arrow = Rect;
                    Arrow.left = Arrow.right - Scaled(13);
                    SetTextColor(Dc, Colors.Muted);
                    DrawTextW(Dc, L"›", 1, &Arrow, Single | DT_CENTER);
                    Rect.right = Arrow.left - Scaled(5);
                }
                if (!Detail.empty())
                {
                    auto Value = Rect;
                    Value.left = std::max(Value.left + Scaled(86), Value.right - Scaled(132));
                    SetTextColor(Dc, Enabled ? Colors.Muted : Colors.Disabled);
                    DrawTextW(Dc, Detail.c_str(), -1, &Value, Single | DT_RIGHT);
                    Rect.right = Value.left - Scaled(8);
                }
                SetTextColor(Dc, Ink);
                DrawTextW(Dc, Label, -1, &Rect,
                    Single | (RateCell || BitrateCell || ScaleCell ? DT_CENTER : 0));
            }
            else if (!Detail.empty() && Item.rcItem.bottom - Item.rcItem.top >= Scaled(42))
            {
                auto Title = Rect;
                Title.top += Scaled(5);
                Title.bottom = (Rect.top + Rect.bottom) / 2 + Scaled(2);
                DrawTextW(Dc, Label, -1, &Title, Single);
                auto Subtitle = Rect;
                Subtitle.top = Title.bottom - Scaled(2);
                Subtitle.bottom -= Scaled(4);
                SetTextColor(Dc, Enabled ? Colors.Muted : Colors.Disabled);
                DrawTextW(Dc, Detail.c_str(), -1, &Subtitle, Single);
            }
            else
            {
                const std::wstring Text = DetachedTab ? std::wstring(Label) + L" ↗" : Label;
                DrawTextW(Dc, Text.c_str(), -1, &Rect,
                    Single | (Id == RetryId || IsTab || Primary ? DT_CENTER : DT_LEFT));
            }
            RestoreDC(Dc, Saved);
            return true;
        }

        bool SessionActive() const
        {
            const HWND Active = GetActiveWindow();
            return Window && !Closing && !LocalDialog && IsWindowEnabled(Window) && !IsIconic(Window) &&
                (Active == Window || IsMenuPopup(Active) || IsToolPopup(Active));
        }

        bool CanControl() const
        {
            return Ready && !CanRetry && SessionActive();
        }

        bool VideoInputAllowed() const
        {
            return !ViewOnly && !InputPaused && !PanelOpen && !ExternalPanelOpen && !MovingWindow &&
                CanControl() && Surface;
        }

        bool SurfaceFocused() const
        {
            return VideoInputAllowed() && GetFocus() == Surface;
        }

        void Emit(Input Event)
        {
            InputTouched = true;
            if (ActiveEmbeddedDisplay != 0 && Callbacks.InputForDisplay)
                Callbacks.InputForDisplay(Event, ActiveEmbeddedDisplay);
            else if (Callbacks.Input)
                Callbacks.Input(Event);
        }

        void SetPointerMode(bool TouchInput)
        {
            if (LastInputTouch != TouchInput)
            {
                LastInputTouch = TouchInput;
                POINT Cursor{};
                if (GetCursorPos(&Cursor) && WindowFromPoint(Cursor) == Surface)
                    SetCursor(TouchInput
                            ? nullptr
                            : reinterpret_cast<HCURSOR>(GetClassLongPtrW(Surface, GCLP_HCURSOR)));
            }
            // PC 桌面鼠标控制使用零延迟本机硬件指针，隐藏被控端画面中的延迟重影指针；
            // 仅在移动端触控板模式或游戏相对鼠标锁定时才启用被控端光标显示。
            const bool Visible = (TouchInput && Trackpad) || GameMouseLocked;
            if (Ready && Visible != CaptureCursorVisible)
            {
                CaptureCursorVisible = Visible;
                Emit({InputKind::CaptureCursor, static_cast<std::uint16_t>(Visible)});
            }
        }

        static bool TouchMouseMessage()
        {
            INPUT_MESSAGE_SOURCE Source{};
            if (GetCurrentInputMessageSource(&Source) && Source.deviceType == IMDT_TOUCH)
                return true;
            constexpr DWORD TabletMouseMask = 0xffffff80u, TouchMouseSignature = 0xff515780u;
            return (static_cast<DWORD>(GetMessageExtraInfo()) & TabletMouseMask) == TouchMouseSignature;
        }

        bool IgnoreMouseMessage()
        {
            if (TouchMouseMessage())
                return true;
            if (Touch.Active())
                Release();
            return false;
        }

        void SetGameMouseLock(bool Locked)
        {
            if (Locked && (!Surface || !VideoInputAllowed()))
                Locked = false;
            if (GameMouseLocked == Locked)
                return;
            GameMouseLocked = Locked;
            if (Locked)
            {
                if (!RawMouseRegistered && Surface)
                {
                    RAWINPUTDEVICE Device{};
                    Device.usUsagePage = 0x01;
                    Device.usUsage = 0x02;
                    Device.dwFlags = 0;
                    Device.hwndTarget = Surface;
                    RawMouseRegistered = RegisterRawInputDevices(&Device, 1, sizeof(Device)) != FALSE;
                }
                RECT Clip{};
                if (Surface && GetClientRect(Surface, &Clip))
                {
                    MapWindowPoints(Surface, nullptr, reinterpret_cast<LPPOINT>(&Clip), 2);
                    ClipCursor(&Clip);
                }
                SetCursor(nullptr);
            }
            else
            {
                ClipCursor(nullptr);
                if (RawMouseRegistered && Surface)
                {
                    RAWINPUTDEVICE Device{};
                    Device.usUsagePage = 0x01;
                    Device.usUsage = 0x02;
                    Device.dwFlags = RIDEV_REMOVE;
                    Device.hwndTarget = nullptr;
                    RegisterRawInputDevices(&Device, 1, sizeof(Device));
                    RawMouseRegistered = false;
                }
                if (Surface)
                    SetCursor(reinterpret_cast<HCURSOR>(GetClassLongPtrW(Surface, GCLP_HCURSOR)));
            }
            if (Ready)
            {
                const bool Visible = (LastInputTouch && Trackpad) || GameMouseLocked;
                if (Visible != CaptureCursorVisible)
                {
                    CaptureCursorVisible = Visible;
                    Emit({InputKind::CaptureCursor, static_cast<std::uint16_t>(Visible)});
                }
            }
        }

        void HandleRawMouseInput(LPARAM LParam)
        {
            if (!GameMouseLocked || !VideoInputAllowed())
                return;
            auto EmitDelta = [this](LONG Dx, LONG Dy)
            {
                int RemainingX = static_cast<int>(Dx);
                int RemainingY = static_cast<int>(Dy);
                while (RemainingX != 0 || RemainingY != 0)
                {
                    const int StepX = std::clamp(RemainingX, -4096, 4096);
                    const int StepY = std::clamp(RemainingY, -4096, 4096);
                    RemainingX -= StepX;
                    RemainingY -= StepY;
                    Emit({InputKind::RawRelativeMove,
                        static_cast<std::uint16_t>(static_cast<std::int16_t>(StepX)),
                        static_cast<std::uint16_t>(static_cast<std::int16_t>(StepY))});
                }
            };
            // 先读取当前消息，再一次性批量抽干内核高回报率鼠标队列（适配 1000Hz~8000Hz 电竞鼠标）。
            LONG TotalX = 0, TotalY = 0;
            RAWINPUT Single{};
            UINT SingleSize = sizeof(Single);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(LParam), RID_INPUT, &Single, &SingleSize,
                    sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1) &&
                Single.header.dwType == RIM_TYPEMOUSE &&
                (Single.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0)
            {
                TotalX += Single.data.mouse.lLastX;
                TotalY += Single.data.mouse.lLastY;
            }
            alignas(8) std::array<BYTE, 4096> Buffer{};
            for (int Batch = 0; Batch < 4; ++Batch)
            {
                UINT Bytes = static_cast<UINT>(Buffer.size());
                const UINT Count = GetRawInputBuffer(reinterpret_cast<PRAWINPUT>(Buffer.data()), &Bytes,
                    sizeof(RAWINPUTHEADER));
                if (Count == 0 || Count == static_cast<UINT>(-1))
                    break;
                auto* Entry = reinterpret_cast<PRAWINPUT>(Buffer.data());
                for (UINT I = 0; I < Count; ++I)
                {
                    if (Entry->header.dwType == RIM_TYPEMOUSE &&
                        (Entry->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0)
                    {
                        TotalX += Entry->data.mouse.lLastX;
                        TotalY += Entry->data.mouse.lLastY;
                    }
                    // 手动按 8 字节对齐步进，避免 Windows SDK NEXTRAWINPUTBLOCK 宏在 WIN32_LEAN_AND_MEAN 下依赖 QWORD。
                    const auto NextAddress =
                        (reinterpret_cast<std::uintptr_t>(Entry) + Entry->header.dwSize + 7u) &
                        ~std::uintptr_t{7};
                    Entry = reinterpret_cast<PRAWINPUT>(NextAddress);
                }
            }
            if (TotalX != 0 || TotalY != 0)
                EmitDelta(TotalX, TotalY);
        }

        void Release(bool NotifyPeer = true)
        {
            SetGameMouseLock(false);
            const auto Epoch = ++InputEpoch;
            const bool HadInput = std::exchange(InputTouched, false) || PendingMove.has_value();
            PendingMove.reset();
            Touch.Reset();
            Captured.reset();
            PressedKeys.reset();
            if (NotifyPeer && Ready && HadInput && Callbacks.Input)
                Callbacks.Input({InputKind::Release});
            if (Epoch == InputEpoch && Captured.none() && Surface && GetCapture() == Surface)
                ReleaseCapture();
        }

        std::optional<Input> Position(int X, int Y, bool ClampToVideo = false) const
        {
            RECT Area{};
            GetClientRect(Surface, &Area);
            const auto [ActiveW, ActiveH] = ActiveVideoSize();
            const auto Viewport = FitVideo({0, 0, Area.right, Area.bottom}, ActiveW, ActiveH);
            const auto Point = ClampToVideo ? Viewport.MapClamped(X, Y) : Viewport.Map(X, Y);
            if (Point)
                return Input{InputKind::Move, (*Point)[0], (*Point)[1]};
            return {};
        }

        bool HandleWheel(UINT Message, WPARAM WParam, LPARAM LParam)
        {
            if (!VideoInputAllowed())
                return false;
            if (IgnoreMouseMessage())
                return true;
            if (GameMouseLocked)
            {
                // 游戏锁鼠模式下滚轮直接发送，禁止附带绝对坐标防止镜头瞬移
                Emit({InputKind::Wheel, static_cast<std::uint16_t>(GET_WHEEL_DELTA_WPARAM(WParam)),
                    static_cast<std::uint16_t>(Message == WM_MOUSEHWHEEL)});
                return true;
            }
            POINT Point{GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam)};
            if (!ScreenToClient(Surface, &Point))
                return false;
            const auto Move = Position(Point.x, Point.y);
            if (!Move)
                return false;
            SetPointerMode(false);
            PendingMove = Move;
            SendOrdered({InputKind::Wheel, static_cast<std::uint16_t>(GET_WHEEL_DELTA_WPARAM(WParam)),
                static_cast<std::uint16_t>(Message == WM_MOUSEHWHEEL)});
            return true;
        }

        bool HandleTouch(UINT Message, WPARAM Param)
        {
            const auto Id = GET_POINTERID_WPARAM(Param);
            const bool Tracked = Touch.Contains(Id);
            POINTER_INFO Info{};
            if (!GetPointerInfo(Id, &Info))
            {
                if (Tracked && (Message == WM_POINTERUP || !IS_POINTER_INCONTACT_WPARAM(Param)))
                    Release();
                return Tracked;
            }
            if (Info.pointerType != PT_TOUCH)
                return false;
            if (Info.pointerFlags & POINTER_FLAG_CANCELED)
            {
                if (Tracked)
                    Release();
                return true;
            }
            const bool Down = Message == WM_POINTERDOWN;
            if (Down && Captured.any())
                return true;
            if (Down && PanelOpen)
            {
                DismissPanel();
                return true;
            }
            if (Down && CanControl())
                FocusLocal(Surface);
            if (!SurfaceFocused())
            {
                if (Tracked)
                    Release();
                return true;
            }
            auto P = Info.ptPixelLocation;
            RECT Bounds{};
            if (!ScreenToClient(Surface, &P) || !GetClientRect(Surface, &Bounds))
            {
                if (Tracked)
                    Release();
                return true;
            }
            if (Down && !Touch.Active() && Fullscreen && !DockVisible && P.y >= 0 && P.y < Scaled(8) &&
                std::abs(P.x - Bounds.right / 2) < Scaled(86))
            {
                ShowPanel(PanelPage::Menu);
                return true;
            }
            const auto Phase = Down       ? TouchPhase::Down
                : Message == WM_POINTERUP ? TouchPhase::Up
                                          : TouchPhase::Move;
            const auto [ActiveW, ActiveH] = ActiveVideoSize();
            const auto Viewport =
                FitVideo({0, 0, static_cast<int>(Bounds.right), static_cast<int>(Bounds.bottom)}, ActiveW,
                    ActiveH);
            if (Down && Viewport.Map(P.x, P.y))
                SetPointerMode(true);
            const auto Dpi = GetDpiForWindow(Window);
            const auto Samples =
                Touch.Update({Id, Phase, static_cast<int>(P.x), static_cast<int>(P.y), Clock::now()},
                    Viewport, Dpi ? Dpi : 96, Trackpad && RelativePointer);
            const auto Epoch = InputEpoch;
            for (const auto& Event : Samples.Items())
            {
                if (Epoch != InputEpoch || !SurfaceFocused())
                    break;
                SendOrdered(Event);
            }
            return true;
        }

        void FlushMove()
        {
            if (MovePosted)
            {
                MovePosted = false;
            }
            auto Move = std::exchange(PendingMove, std::nullopt);
            if (Move && VideoInputAllowed())
            {
                LastMoveEmit = Clock::now();
                Emit(*Move);
            }
        }

        void ScheduleMove()
        {
            if (MovePosted || !PendingMove)
                return;
            // 零定时器延迟合并：严禁使用 SetTimer(..., 3)（Windows 会向上对齐到 10~15.625ms 导致拖动发黏/卡顿）；
            // 改用 PostMessageW 在当前消息循环下一拍立即冲刷，延迟 <0.5ms 且完整保留高频鼠标合并能力。
            MovePosted = PostMessageW(Window, FlushMouseMessage, InputEpoch, 0) != 0;
            if (!MovePosted)
                FlushMove();
        }

        void OnMoveMessage(UINT_PTR Epoch)
        {
            MovePosted = false;
            if (Epoch == InputEpoch)
                FlushMove();
            else
                ScheduleMove(); // Only a new notification may deliver a new focus/session's input.
        }

        void SendOrdered(Input Event)
        {
            const auto Epoch = InputEpoch;
            FlushMove();
            if (Epoch == InputEpoch && VideoInputAllowed())
                Emit(Event);
        }

        void FocusLocal(HWND Target) const
        {
            if (SessionActive() && Target && IsWindowVisible(Target) && IsWindowEnabled(Target))
                SetFocus(Target);
        }

        void FocusVideoOrRetry() const
        {
            if (!PanelOpen && !ExternalPanelOpen)
                FocusLocal(CanRetry ? (Callbacks.Retry ? Retry : MenuButton) : Surface);
        }

        void DismissPanel(bool RestoreFocus = true)
        {
            if (!std::exchange(PanelOpen, false))
                return;
            StopSubmenuHover();
            StopLeafHover();
            SubmenuOrigin.reset();
            LastMenuPointer.reset();
            LeafOrigin.reset();
            LastSubPointer.reset();
            LeafPage = PanelPage::Menu;
            AdjustingBitrate = false;
            if (ToolPane)
                SendMessageW(ToolPane, WM_CLOSE, 0, 0);
            if (LeafPanel)
                ShowWindow(LeafPanel, SW_HIDE);
            if (SubPanel)
                ShowWindow(SubPanel, SW_HIDE);
            if (Panel)
                ShowWindow(Panel, SW_HIDE);
            InvalidateRect(MenuButton, nullptr, FALSE);
            if (RestoreFocus)
                FocusLocal(CanRetry && Callbacks.Retry ? Retry : Surface);
            if (Fullscreen)
                SetTimer(Window, FullscreenDockTimer, 1300, nullptr);
        }

        void ShowLeafPanel(PanelPage Next)
        {
            if (!PanelOpen || ToolPane)
                return;
            StopLeafHover();
            if (LeafPage == Next)
                return;
            LeafPage = Next;
            if (Next == PanelPage::ScreenSizes)
                PopulateScreenModes();
            UpdatePanelButtons();
            LayoutPanel();
        }

        void ShowPanel(PanelPage Next, bool TakeFocus = true)
        {
            if (!SessionActive())
                return;
            const auto Revision = SessionRevision;
            if (!PanelOpen)
                Release();
            if (Revision != SessionRevision || !SessionActive())
                return;
            StopSubmenuHover();
            StopLeafHover();
            // 3 级页（其他分辨率 / 触控模式 / 剪贴板）在保留 2 级菜单的前提下于 3 级弹出窗展开
            if (Next == PanelPage::ScreenSizes || Next == PanelPage::Touch || Next == PanelPage::Clipboard)
            {
                const PanelPage ParentPage = Next == PanelPage::ScreenSizes ? PanelPage::Displays
                    : Next == PanelPage::Touch                              ? PanelPage::Peripherals
                                                                            : PanelPage::Tools;
                if (!PanelOpen || Page != ParentPage)
                {
                    PanelOpen = true;
                    Page = ParentPage;
                    if (ParentPage == PanelPage::Displays)
                        PopulateDisplays();
                }
                ShowLeafPanel(Next);
                return;
            }
            if (!PanelOpen || Next != Page || ToolPane || LeafPage != PanelPage::Menu)
            {
                if (ToolPane)
                    SendMessageW(ToolPane, WM_CLOSE, 0, 0);
                AdjustingBitrate = false;
                const bool WasOpen = PanelOpen;
                PanelOpen = true;
                Page = Next;
                LeafPage = PanelPage::Menu;
                LeafOrigin.reset();
                LastSubPointer.reset();
                if (Next == PanelPage::Displays)
                    PopulateDisplays();
                if (Next == PanelPage::Connection)
                {
                    ConnectionDetails = CanRetry;
                    SetWindowTextW(Control(ReportModeId), ConnectionDetails ? L"实时概览" : L"诊断日志");
                    ReportWheelRemainder = 0;
                }
                UpdatePanelButtons();
                LayoutPanel();
                if (!WasOpen && MenuButton)
                    InvalidateRect(MenuButton, nullptr, FALSE);
                if (ReportVisible())
                    UpdateReport(true);
            }
            if (!TakeFocus)
                return;
            HWND Target = MenuButton;
            switch (Page)
            {
            case PanelPage::Menu:
                Target = IsWindowEnabled(Control(DisplayId)) ? Control(DisplayId)
                    : IsWindowEnabled(Control(QualityId))    ? Control(QualityId)
                                                             : Control(FullscreenId);
                break;
            case PanelPage::Tools:
                Target = IsWindowEnabled(Control(FilesId)) ? Control(FilesId) : Control(DetailsId);
                break;
            case PanelPage::Connection:
                Target = Report;
                break;
            case PanelPage::Window:
                Target = Control(FitId);
                break;
            case PanelPage::Audio:
                Target = IsWindowEnabled(Control(MuteId)) ? Control(MuteId) : Control(AudioId);
                break;
            case PanelPage::Security:
                Target = Control(ViewOnlyId);
                break;
            case PanelPage::Peripherals:
                Target = Control(TouchId);
                break;
            case PanelPage::Displays:
                Target = Control(Displays.empty() ? DisplayOptionsId : DisplayListId);
                break;
            case PanelPage::Presets:
                Target = Control(Callbacks.Quality || Callbacks.QualityProfile ? FirstQualityId
                        : Callbacks.QuickQuality                               ? FirstRateId
                                                                               : QualityOptionsId);
                break;
            default:
                break;
            }
            FocusLocal(Target);
        }

        void StopSubmenuHover()
        {
            if (std::exchange(DeferredMenuAction, 0u))
                KillTimer(Window, SubmenuHoverTimer);
        }

        void StopLeafHover()
        {
            if (std::exchange(DeferredLeafAction, 0u))
                KillTimer(Window, LeafHoverTimer);
        }

        void HoverMenuRow(unsigned Id, POINT ScreenPointer)
        {
            if (!PanelOpen || ToolPane)
                return;
            if (std::ranges::find(MenuActions, Id) == MenuActions.end())
            {
                StopSubmenuHover();
                LastMenuPointer.reset();
                SubmenuOrigin.reset();
                return;
            }
            const auto Previous = std::exchange(LastMenuPointer, ScreenPointer);
            if (Id == MenuAction(Page))
            {
                SubmenuOrigin = ScreenPointer;
                StopSubmenuHover();
                return;
            }
            const auto Next = MenuPage(Id);
            if (Next == Page)
                return;
            const bool MovingTowardSub = Previous &&
                (SubOpensLeft ? (ScreenPointer.x < Previous->x) : (ScreenPointer.x > Previous->x));
            if (MovingTowardSub && SubmenuOrigin && !IsRectEmpty(&SubmenuBounds) &&
                AimingAtSubmenu(*SubmenuOrigin, ScreenPointer, SubmenuBounds, Scaled(10)))
            {
                if (DeferredMenuAction)
                {
                    DeferredMenuAction = Id;
                    return;
                }
                if (SetTimer(Window, SubmenuHoverTimer, 240, nullptr))
                {
                    DeferredMenuAction = Id;
                    return;
                }
            }
            ShowPanel(Next, false);
            SubmenuOrigin = Next == PanelPage::Menu ? std::nullopt : std::optional(ScreenPointer);
        }

        void HoverSubmenuRow(unsigned Id, POINT ScreenPointer)
        {
            if (!PanelOpen || ToolPane)
                return;
            const auto Previous = std::exchange(LastSubPointer, ScreenPointer);
            const auto TargetLeaf = LeafMenuPage(Id);
            if (TargetLeaf != PanelPage::Menu && Id == LeafAction(LeafPage))
            {
                LeafOrigin = ScreenPointer;
                StopLeafHover();
                return;
            }
            if (TargetLeaf != PanelPage::Menu && IsWindowEnabled(Control(Id)))
            {
                StopLeafHover();
                ShowLeafPanel(TargetLeaf);
                LeafOrigin = ScreenPointer;
                return;
            }
            if (LeafPage == PanelPage::Menu)
                return;
            const bool MovingTowardLeaf = Previous &&
                (LeafOpensLeft ? (ScreenPointer.x < Previous->x) : (ScreenPointer.x > Previous->x));
            if (MovingTowardLeaf && LeafOrigin && !IsRectEmpty(&LeafBounds) &&
                AimingAtSubmenu(*LeafOrigin, ScreenPointer, LeafBounds, Scaled(10)))
            {
                if (DeferredLeafAction)
                {
                    DeferredLeafAction = Id;
                    return;
                }
                if (SetTimer(Window, LeafHoverTimer, 240, nullptr))
                {
                    DeferredLeafAction = Id;
                    return;
                }
            }
            ShowLeafPanel(PanelPage::Menu);
            LeafOrigin.reset();
        }

        void CommitSubmenuHover()
        {
            const auto Id = DeferredMenuAction;
            StopSubmenuHover();
            if (!Id || !PanelOpen || ToolPane)
                return;
            POINT Pointer{};
            if (!GetCursorPos(&Pointer) || WindowFromPoint(Pointer) != Control(Id))
                return;
            ShowPanel(MenuPage(Id), false);
            SubmenuOrigin = Pointer;
        }

        void CommitLeafHover()
        {
            const auto Id = DeferredLeafAction;
            StopLeafHover();
            if (!PanelOpen || ToolPane)
                return;
            POINT Pointer{};
            if (!GetCursorPos(&Pointer) || (Id && WindowFromPoint(Pointer) != Control(Id)))
                return;
            const auto TargetLeaf = LeafMenuPage(Id);
            ShowLeafPanel(TargetLeaf);
            LeafOrigin = TargetLeaf == PanelPage::Menu ? std::nullopt : std::optional(Pointer);
        }

        bool RevealAtTop(WPARAM MouseKeys, LPARAM Point)
        {
            constexpr WPARAM Buttons = MK_LBUTTON | MK_RBUTTON | MK_MBUTTON | MK_XBUTTON1 | MK_XBUTTON2;
            if (!Fullscreen || DockVisible || PanelOpen || Captured.any() || (MouseKeys & Buttons))
                return false;
            const int Y = GET_Y_LPARAM(Point), X = GET_X_LPARAM(Point);
            if (Y < 0 || Y >= Scaled(8) || std::abs(X - StageBounds.right / 2) > Scaled(86) ||
                !SessionActive())
                return false;
            DockVisible = true;
            Layout();
            SetTimer(Window, FullscreenDockTimer, 1300, nullptr);
            return true;
        }

        void ExpireDock()
        {
            if (PanelOpen || CanRetry)
                return;
            POINT Cursor{};
            RECT Dock{};
            GetCursorPos(&Cursor);
            GetWindowRect(MenuButton, &Dock);
            InflateRect(&Dock, Scaled(16), Scaled(10));
            if (PtInRect(&Dock, Cursor))
                return;
            KillTimer(Window, FullscreenDockTimer);
            DockVisible = false;
            if (GetFocus() == MenuButton)
                FocusLocal(Surface);
            Layout();
        }

        void ToggleFullscreen(bool FromShortcut = true)
        {
            if (FromShortcut && !SessionActive())
                return;
            Release();
            if (FromShortcut && !SessionActive())
                return;
            DismissPanel(false);
            Fullscreen = !Fullscreen;
            DockVisible = false;
            KillTimer(Window, FullscreenDockTimer);
            if (Fullscreen)
            {
                Placement.length = sizeof(Placement);
                GetWindowPlacement(Window, &Placement);
                MONITORINFO Info{sizeof(Info)};
                GetMonitorInfoW(MonitorFromWindow(Window, MONITOR_DEFAULTTONEAREST), &Info);
                SetWindowLongPtrW(Window, GWL_STYLE, WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN);
                ApplyCaptionFrame();
                const auto Rect = Info.rcMonitor;
                SetWindowPos(Window, HWND_TOP, Rect.left, Rect.top, Rect.right - Rect.left,
                    Rect.bottom - Rect.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
            }
            else
            {
                SetWindowLongPtrW(Window, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN);
                ApplyCaptionFrame();
                SetWindowPlacement(Window, &Placement);
                SetWindowPos(Window, nullptr, 0, 0, 0, 0,
                    SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
                FitInitialWindow();
            }
            SetWindowTextW(Control(FullscreenId), Fullscreen ? L"退出全屏" : L"全屏");
            ApplyTheme();
            Layout();
            FocusLocal(CanRetry && Callbacks.Retry ? Retry : Surface);
            if (Callbacks.FullscreenChanged)
                Callbacks.FullscreenChanged(Fullscreen);
        }

        void UpdateReport(bool NewPage = false)
        {
            if (!ReportVisible())
                return;
            std::wstring Text;
            if (ConnectionDetails && Callbacks.Details && !CanRetry)
            {
                const auto Revision = SessionRevision;
                Text = Callbacks.Details();
                if (!Window || !ReportVisible() || !ConnectionDetails || Revision != SessionRevision)
                    return;
            }
            if (Text.empty())
            {
                Text = L"设备  " + DeviceName + (CanRetry ? L"\r\n断开原因  " : L"\r\n状态  ") + LastStatus;
                if (VideoWidth && VideoHeight)
                    Text +=
                        L"\r\n分辨率  " + std::to_wstring(VideoWidth) + L" × " + std::to_wstring(VideoHeight);
                if (!CanRetry)
                    Text += L"\r\n\r\n" + Performance.Readings();
            }
            if (!NewPage && Text == LastReport)
                return;
            LastReport = std::move(Text);
            std::wstring Lines;
            Lines.reserve(LastReport.size());
            for (auto Ch : LastReport)
            {
                if (Ch == L'\n' && (Lines.empty() || Lines.back() != L'\r'))
                    Lines.push_back(L'\r');
                Lines.push_back(Ch);
            }
            DWORD Start = 0, End = 0;
            const auto FirstLine = NewPage ? 0 : SendMessageW(Report, EM_GETFIRSTVISIBLELINE, 0, 0);
            if (!NewPage)
                SendMessageW(Report, EM_GETSEL, reinterpret_cast<WPARAM>(&Start),
                    reinterpret_cast<LPARAM>(&End));
            SetWindowTextW(Report, Lines.c_str());
            SendMessageW(Report, EM_SETSEL, Start, End);
            SendMessageW(Report, EM_LINESCROLL, 0,
                FirstLine - SendMessageW(Report, EM_GETFIRSTVISIBLELINE, 0, 0));
        }

        void ScrollReport(int Delta)
        {
            ReportWheelRemainder += Delta;
            const auto Steps = ReportWheelRemainder / WHEEL_DELTA;
            ReportWheelRemainder %= WHEEL_DELTA;
            if (!Steps)
                return;
            UINT Lines = 3;
            SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &Lines, 0);
            if (Lines == WHEEL_PAGESCROLL)
            {
                for (int Remaining = std::abs(Steps); Remaining > 0; --Remaining)
                    SendMessageW(Report, EM_SCROLL, Steps > 0 ? SB_PAGEUP : SB_PAGEDOWN, 0);
            }
            else
            {
                SendMessageW(Report, EM_LINESCROLL, 0, -Steps * static_cast<int>(std::min(Lines, 100u)));
            }
        }

        void PopulateDisplays() const
        {
            const auto List = Control(DisplayListId);
            SendMessageW(List, LB_RESETCONTENT, 0, 0);
            for (const auto& Mode : Displays)
            {
                const bool Current = IsCurrentDisplay(Mode);
                const auto Label = DisplayName(Mode) + L"   " + std::to_wstring(Mode.Width) + L" × " +
                    std::to_wstring(Mode.Height) + (Mode.Hdr ? L" · HDR" : L"") +
                    (Current ? L" · 当前" : L"");
                const auto Index =
                    SendMessageW(List, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(Label.c_str()));
                if (Index < 0)
                    continue;
                SendMessageW(List, LB_SETITEMDATA, Index, Mode.Id);
                if (Current || Index == 0)
                    SendMessageW(List, LB_SETCURSEL, Index, 0);
            }
        }

        void PopulateScreenModes()
        {
            SortedModes.clear();
            ModeScrollY = 0;
            ModeHoverIdx = -1;
            if (ModeOptions)
            {
                SortedModes = ModeOptions->Sizes;
                // 确保主控端当前物理屏幕分辨率也始终出现在「其他分辨率」列表中
                if (const auto LocalSz = LocalScreenSize(); LocalSz.Width >= 640 && LocalSz.Height >= 480)
                {
                    if (std::ranges::find(SortedModes, LocalSz) == SortedModes.end())
                        SortedModes.push_back(LocalSz);
                }
                std::ranges::sort(SortedModes,
                    [](const ScreenSize& A, const ScreenSize& B)
                    {
                        const auto Pa = std::uint64_t{A.Width} * A.Height;
                        const auto Pb = std::uint64_t{B.Width} * B.Height;
                        return Pa != Pb ? Pa > Pb : A.Width > B.Width;
                    });
                SortedModes.erase(std::unique(SortedModes.begin(), SortedModes.end()), SortedModes.end());
            }
            if (ModeScrollView)
                InvalidateRect(ModeScrollView, nullptr, FALSE);
        }

        void ChooseScreenMode(int Index = -1)
        {
            if (!ModeOptions || !Callbacks.ScreenResolution || !CanControl())
                return;
            if (Index < 0)
                Index = ModeHoverIdx;
            if (Index < 0 || static_cast<std::size_t>(Index) >= SortedModes.size())
                return;
            const auto Size = SortedModes[static_cast<std::size_t>(Index)];
            DismissPanel();
            if (CanControl())
                Callbacks.ScreenResolution(Size);
        }

        unsigned ConfiguredBitrateMbps() const
        {
            return std::min(MaxBitrateMbps, (ConfiguredKbps + 500) / 1000);
        }

        void SetBitrateLabel(unsigned Mbps) const
        {
            const auto Label = Mbps ? L"码率 · " + std::to_wstring(Mbps) + L" Mbps" : L"码率 · 自动";
            SetWindowTextW(Control(BitrateTitleId), Label.c_str());
        }

        LRESULT DrawBitrateSlider(const NMCUSTOMDRAW& Item) const
        {
            if (Item.dwDrawStage != CDDS_PREPAINT)
                return CDRF_DODEFAULT;
            RECT Area{}, Rail{}, Thumb{};
            GetClientRect(Item.hdr.hwndFrom, &Area);
            SendMessageW(Item.hdr.hwndFrom, TBM_GETCHANNELRECT, 0, reinterpret_cast<LPARAM>(&Rail));
            SendMessageW(Item.hdr.hwndFrom, TBM_GETTHUMBRECT, 0, reinterpret_cast<LPARAM>(&Thumb));
            const LONG X = (Thumb.left + Thumb.right) / 2;
            const LONG Y = (Area.top + Area.bottom) / 2;
            const int Height = Scaled(2), Radius = Scaled(5);
            const bool Enabled = IsWindowEnabled(Item.hdr.hwndFrom);
            const auto Accent = Enabled ? Colors.Accent : Colors.Disabled;
            detail::Fill(Item.hdc, Area, Colors.Field);
            detail::RoundedBox(Item.hdc, {Rail.left, Y - Height, Rail.right, Y + Height}, 2 * Height,
                Colors.Edge, Colors.Edge);
            if (X > Rail.left)
                detail::RoundedBox(Item.hdc, {Rail.left, Y - Height, X, Y + Height}, 2 * Height, Accent,
                    Accent);
            if ((Item.uItemState & CDIS_FOCUS) || GetFocus() == Item.hdr.hwndFrom)
            {
                const int Ring = Radius + Scaled(3);
                detail::RoundedBox(Item.hdc, {X - Ring, Y - Ring, X + Ring, Y + Ring}, 2 * Ring, Colors.Field,
                    Accent);
            }
            detail::RoundedBox(Item.hdc, {X - Radius, Y - Radius, X + Radius, Y + Radius}, 2 * Radius, Accent,
                Accent);
            return CDRF_SKIPDEFAULT;
        }

        void AdjustBitrate(unsigned Action)
        {
            if (!PanelOpen || Page != PanelPage::Presets || !Callbacks.QuickQuality || !CanControl())
                return;
            const auto Position =
                static_cast<unsigned>(SendMessageW(Control(BitrateSliderId), TBM_GETPOS, 0, 0));
            SetBitrateLabel(Position);
            AdjustingBitrate = Action != TB_ENDTRACK;
            if (!AdjustingBitrate && Position != ConfiguredBitrateMbps())
                Callbacks.QuickQuality(std::nullopt, Position * 1000);
        }

        void UpdatePanelButtons() const
        {
            if (!PanelOpen)
                return;
            EnableWindow(Control(QualityId),
                Ready &&
                    (Callbacks.Configure || Callbacks.Quality || Callbacks.QualityProfile ||
                        Callbacks.QuickQuality));
            EnableWindow(Control(DisplayId),
                Ready && (Callbacks.CreateExtendedDisplay || Callbacks.OpenDisplays ||
                             (!Displays.empty() && Callbacks.SelectDisplay)));
            const bool HasExtendVirtual = std::ranges::any_of(Displays,
                [](const DisplayMode& D) { return D.IsVirtual && !D.Primary; });
            SetWindowTextW(Control(DisplayOptionsId), HasExtendVirtual ? L"删除虚拟屏" : L"创建虚拟屏");
            EnableWindow(Control(DisplayOptionsId),
                Ready && (HasExtendVirtual ? static_cast<bool>(Callbacks.RemoveExtendedDisplay || Callbacks.OpenDisplays)
                                           : static_cast<bool>(Callbacks.CreateExtendedDisplay || Callbacks.OpenDisplays)));
            EnableWindow(Control(SourceSizeId), Ready && SourceSize.Width && Callbacks.ScreenResolution);
            const bool LocalPhysicalMatch = ModeOptions &&
                std::ranges::find(ModeOptions->Sizes, LocalScreenSize()) != ModeOptions->Sizes.end();
            EnableWindow(Control(LocalSizeId),
                Ready && Callbacks.ScreenResolution && (LocalPhysicalMatch || Callbacks.OpenDisplays));
            EnableWindow(Control(ScreenSizesId),
                Ready && Callbacks.ScreenResolution && ModeOptions && !ModeOptions->Sizes.empty());
            EnableWindow(Control(QualityOptionsId), Ready && Callbacks.Configure);
            EnableWindow(Control(FollowRateId), Ready && Callbacks.QuickQuality);
            for (unsigned Index = 0; Index < 4; ++Index)
                EnableWindow(Control(FirstQualityId + Index),
                    Ready && (Callbacks.Quality || (Index < 2 && Callbacks.QualityProfile)));
            for (unsigned Index = 0; Index < FrameRates.size(); ++Index)
                EnableWindow(Control(FirstRateId + Index),
                    Ready && Callbacks.QuickQuality && FrameRates[Index] <= MaxFps);
            const auto Slider = Control(BitrateSliderId);
            EnableWindow(Slider, Ready && Callbacks.QuickQuality);
            const unsigned SafeMaxBitrate = std::max(1u, MaxBitrateMbps);
            if (Slider && !AdjustingBitrate)
            {
                const auto Position = std::min(ConfiguredBitrateMbps(), SafeMaxBitrate);
                SendMessageW(Slider, TBM_SETRANGEMAX, TRUE, SafeMaxBitrate);
                SendMessageW(Slider, TBM_SETPOS, TRUE, Position);
                SetBitrateLabel(Position);
            }
            for (unsigned Index = 0; Index < Bitrates.size(); ++Index)
                EnableWindow(Control(FirstBitrateId + Index),
                    Ready && Callbacks.QuickQuality && Bitrates[Index] <= SafeMaxBitrate * 1000u);
            for (unsigned Index = 0; Index < ScreenScaleSteps.size(); ++Index)
                EnableWindow(Control(FirstScaleId + Index),
                    Ready && Callbacks.ScreenScale && ScaleOptions &&
                        std::ranges::find(ScaleOptions->Values, ScreenScaleSteps[Index]) !=
                            ScaleOptions->Values.end());
            SetWindowTextW(Control(ScaleTitleId),
                ScaleOptions ? (L"缩放 · 推荐 " + std::to_wstring(ScaleOptions->Recommended) + L"%").c_str()
                             : L"缩放 · 需被控端允许");
            EnableWindow(Control(DisplayApplyId), Ready && !Displays.empty() && Callbacks.SelectDisplay);
            EnableWindow(Control(AudioId), Ready);
            EnableWindow(Control(MuteId), Ready && AudioShared && Callbacks.MuteAudio);
            EnableWindow(Control(SecurityId), Ready);
            EnableWindow(Control(PeripheralsId), Ready && Callbacks.Input);
            EnableWindow(Control(FitId), Ready && !Fullscreen);
            EnableWindow(Control(MaximizeId), !Fullscreen);
            EnableWindow(Control(DetachId),
                Ready && DisplayStreams && Displays.size() > 1 && Callbacks.DetachDisplay);
            SetWindowTextW(Control(MuteId),
                !AudioShared     ? L"被控端未共享声音"
                    : AudioMuted ? L"恢复播放"
                                 : L"静音");
            EnableWindow(Control(VoiceMicId), Ready && Callbacks.ToggleVoiceMic);
            SetWindowTextW(Control(VoiceMicId), VoiceUplinkActive ? L"关闭麦克风语音" : L"开启麦克风语音");
            SetWindowTextW(Control(ViewOnlyId), ViewOnly ? L"恢复远控输入" : L"仅观看");
            EnableWindow(Control(PrivacyBlankId), Ready && Callbacks.PrivacyBlank);
            SetWindowTextW(Control(PrivacyBlankId), PrivacyBlank ? L"关闭防窥熄屏" : L"防窥熄屏");
            EnableWindow(Control(ScreenshotId), Ready && Callbacks.Screenshot);
            EnableWindow(Control(RecordId), Ready && Callbacks.ToggleRecording);
            SetWindowTextW(Control(RecordId), Recording ? L"停止录屏 (MP4)" : L"本地录屏");
            EnableWindow(Control(TrueColorId), Ready && Callbacks.TrueColor);
            SetWindowTextW(Control(TrueColorId), TrueColor ? L"真彩 4:4:4 · 已开启" : L"真彩 4:4:4 (无损文字)");
            EnableWindow(Control(ToolsId), Ready);
            EnableWindow(Control(ClipboardId), Ready);
            EnableWindow(Control(FilesId), Ready && FilesAvailable && Callbacks.Files);
            EnableWindow(Control(TouchId), Ready && Callbacks.Input);
            EnableWindow(Control(TouchDirectId), Ready && Callbacks.Input);
            EnableWindow(Control(TouchpadId), Ready && RelativePointer && Callbacks.Input);
            EnableWindow(Control(ClipboardSendId), ClipboardReady && Callbacks.Clipboard);
            EnableWindow(Control(ClipboardReadId), ClipboardReady && Callbacks.Clipboard);
            EnableWindow(Control(ClipboardSyncId), ClipboardReady && Callbacks.ClipboardSync);
            SetWindowTextW(Control(ChoiceNoteId),
                ClipboardReady ? L"共享文本需由对方在本次会话授权。" : L"剪贴板当前不可用。");
            SetWindowTextW(Control(ClipboardSyncId), ClipboardSync ? L"关闭自动同步" : L"自动同步文本");
        }

        void OpenDialog(const std::function<void()>& Callback)
        {
            if (!Callback || !CanControl())
                return;
            const auto Revision = SessionRevision;
            Release();
            if (Revision != SessionRevision || !CanControl())
                return;
            DismissPanel(false);
            LocalDialog = true;

            struct Reset
            {
                bool& Flag;

                ~Reset()
                {
                    Flag = false;
                }
            } Reset{LocalDialog};

            Callback();
        }

        void OpenSessionOptions(unsigned Id, std::uint64_t Revision)
        {
            if (!CanControl() || !PanelOpen || ToolPane || Revision != SessionRevision)
                return;
            if (Id == QualityOptionsId && Page == PanelPage::Presets && Callbacks.Configure)
                Callbacks.Configure();
            if (Id == DisplayOptionsId && Page == PanelPage::Displays)
            {
                const bool HasExtendVirtual = std::ranges::any_of(Displays,
                    [](const DisplayMode& D) { return D.IsVirtual && !D.Primary; });
                if (HasExtendVirtual && Callbacks.RemoveExtendedDisplay)
                {
                    DismissPanel();
                    Callbacks.RemoveExtendedDisplay();
                }
                else if (!HasExtendVirtual && Callbacks.CreateExtendedDisplay)
                {
                    DismissPanel();
                    Callbacks.CreateExtendedDisplay();
                }
                else if (Callbacks.OpenDisplays)
                {
                    Callbacks.OpenDisplays();
                }
            }
        }

        void RequestClose()
        {
            if (Closing)
                return;
            Closing = true;
            Release();
            DismissPanel(false);
            UpdateCaptionText();
            if (Callbacks.Closed)
                Callbacks.Closed();
        }

        void Command(unsigned Id)
        {
            if (Id >= CaptionMinId && Id <= CaptionCloseId && IntegratedFrame && !Fullscreen)
            {
                RunCaptionButton(CaptionHits[Id - CaptionMinId]);
                return;
            }
            if (!SessionActive())
                return;
            if (Id == SessionMenuId)
            {
                if (PanelOpen)
                    DismissPanel();
                else
                    ShowPanel(PanelPage::Menu);
                return;
            }
            if (Id == RetryId && CanRetry && Callbacks.Retry)
            {
                Release();
                Callbacks.Retry();
                return;
            }
            if (Id >= FirstTabId && Id < NewDisplayId)
            {
                const auto Index = Id - FirstTabId;
                if (Index < Displays.size())
                    ChooseDisplay(Displays[Index].Id);
                return;
            }
            if (Id == NewDisplayId && CanControl())
            {
                // 顶栏「主显示器」右侧 + 号：直接一键新建并行扩展虚拟桌面（零弹窗、零闪退）
                if (Callbacks.CreateExtendedDisplay)
                {
                    DismissPanel();
                    Callbacks.CreateExtendedDisplay();
                }
                else if (Callbacks.OpenDisplays)
                {
                    ShowPanel(PanelPage::Displays);
                    PostMessageW(Window, OpenSessionOptionsMessage, DisplayOptionsId,
                        static_cast<LPARAM>(SessionRevision));
                }
                return;
            }
            if (!PanelOpen)
                return;
            StopSubmenuHover();
            switch (Id)
            {
            case FullscreenId:
                ToggleFullscreen();
                return;
            case DisconnectId:
                RequestClose();
                return;
            case DetailsId:
                ShowPanel(PanelPage::Connection);
                return;
            case PanelBackId:
                if (Page == PanelPage::ScreenSizes)
                    ShowPanel(PanelPage::Displays);
                else if (Page == PanelPage::Clipboard)
                    ShowPanel(PanelPage::Tools);
                else if (Page == PanelPage::Touch)
                    ShowPanel(PanelPage::Peripherals);
                else
                    ShowPanel(PanelPage::Menu);
                return;
            case ReportModeId:
                if (ReportVisible() && Callbacks.Details)
                {
                    ConnectionDetails = !ConnectionDetails;
                    SetWindowTextW(Control(ReportModeId), ConnectionDetails ? L"实时概览" : L"诊断日志");
                    LayoutPanel();
                    UpdateReport(true);
                    if (ConnectionDetails)
                        FocusLocal(Report);
                }
                return;
            }
            if (!CanControl())
                return;
            switch (Id)
            {
            case QualityId:
                ShowPanel(PanelPage::Presets);
                break;
            case DisplayId:
                ShowPanel(PanelPage::Displays);
                break;
            case QualityOptionsId:
            case DisplayOptionsId:
                // The settings view takes focus and hides this button. Open it after the click has finished.
                PostMessageW(Window, OpenSessionOptionsMessage, Id, static_cast<LPARAM>(SessionRevision));
                break;
            case FollowRateId:
                if (Page == PanelPage::Presets && Callbacks.QuickQuality)
                {
                    DismissPanel();
                    if (CanControl())
                        Callbacks.QuickQuality(0u, std::nullopt);
                }
                break;
            case DisplayApplyId:
                if (Page == PanelPage::Displays && Callbacks.SelectDisplay)
                {
                    const auto List = Control(DisplayListId);
                    const auto Selected = SendMessageW(List, LB_GETCURSEL, 0, 0);
                    if (Selected == LB_ERR)
                        break;
                    const auto Mode = static_cast<unsigned>(SendMessageW(List, LB_GETITEMDATA, Selected, 0));
                    ChooseDisplay(Mode);
                }
                break;
            case SourceSizeId:
            case LocalSizeId:
                if (Callbacks.ScreenResolution && IsWindowEnabled(Control(Id)))
                {
                    const auto Size = Id == SourceSizeId ? ScreenSize{} : LocalScreenSize();
                    DismissPanel();
                    if (CanControl())
                        Callbacks.ScreenResolution(Size);
                }
                break;
            case ScreenSizesId:
                if (ModeOptions && !ModeOptions->Sizes.empty())
                    ShowPanel(PanelPage::ScreenSizes);
                break;
            case DetachId:
                if (DisplayStreams && Callbacks.DetachDisplay && Displays.size() > 1)
                {
                    unsigned TargetId = 0;
                    if (const auto List = Control(DisplayListId))
                    {
                        const auto Selected = SendMessageW(List, LB_GETCURSEL, 0, 0);
                        if (Selected != LB_ERR)
                        {
                            const auto Cand = static_cast<unsigned>(SendMessageW(List, LB_GETITEMDATA, Selected, 0));
                            if (Cand && Cand != Display)
                                TargetId = Cand;
                        }
                    }
                    if (!TargetId)
                    {
                        for (const auto& Mode : Displays)
                        {
                            if (Mode.Id != Display &&
                                std::ranges::find(DetachedDisplays, Mode.Id) == DetachedDisplays.end())
                            {
                                TargetId = Mode.Id;
                                break;
                            }
                        }
                    }
                    if (!TargetId)
                    {
                        for (const auto& Mode : Displays)
                        {
                            if (Mode.Id != Display)
                            {
                                TargetId = Mode.Id;
                                break;
                            }
                        }
                    }
                    if (TargetId)
                    {
                        DismissPanel();
                        Callbacks.DetachDisplay(TargetId);
                    }
                }
                break;
            case WindowId:
                ShowPanel(PanelPage::Window);
                break;
            case AudioId:
                ShowPanel(PanelPage::Audio);
                break;
            case SecurityId:
                ShowPanel(PanelPage::Security);
                break;
            case PeripheralsId:
                ShowPanel(PanelPage::Peripherals);
                break;
            case MuteId:
                if (AudioShared && Callbacks.MuteAudio)
                    Callbacks.MuteAudio(!AudioMuted);
                break;
            case VoiceMicId:
                if (Callbacks.ToggleVoiceMic)
                {
                    DismissPanel();
                    Callbacks.ToggleVoiceMic(!VoiceUplinkActive);
                }
                break;
            case ViewOnlyId:
                Release();
                ViewOnly = !ViewOnly;
                DismissPanel();
                break;
            case PrivacyBlankId:
                if (Callbacks.PrivacyBlank)
                {
                    DismissPanel();
                    Callbacks.PrivacyBlank(!PrivacyBlank);
                }
                break;
            case ScreenshotId:
                if (Callbacks.Screenshot)
                {
                    DismissPanel();
                    Callbacks.Screenshot();
                }
                break;
            case RecordId:
                if (Callbacks.ToggleRecording)
                {
                    DismissPanel();
                    Callbacks.ToggleRecording();
                }
                break;
            case TrueColorId:
                if (Callbacks.TrueColor)
                {
                    DismissPanel();
                    Callbacks.TrueColor(!TrueColor);
                }
                break;
            case FitId:
                DismissPanel();
                if (IsZoomed(Window))
                    ShowWindow(Window, SW_RESTORE);
                InitialFitPending = true;
                {
                    const auto [ActiveW, ActiveH] = ActiveVideoSize();
                    InitialSourceWidth = ActiveW;
                    InitialSourceHeight = ActiveH;
                }
                FitInitialWindow();
                break;
            case MaximizeId:
                DismissPanel();
                RunCaptionButton(HTMAXBUTTON);
                break;
            case ToolsId:
                ShowPanel(PanelPage::Tools);
                break;
            case ClipboardId:
                ShowPanel(PanelPage::Clipboard);
                break;
            case ClipboardSendId:
            case ClipboardReadId:
                if (ClipboardReady && Callbacks.Clipboard)
                    Callbacks.Clipboard(Id == ClipboardReadId);
                break;
            case ClipboardSyncId:
                if (ClipboardReady && Callbacks.ClipboardSync)
                    Callbacks.ClipboardSync(!ClipboardSync);
                break;
            case FilesId:
                if (FilesAvailable)
                    OpenDialog(Callbacks.Files);
                break;
            case TouchId:
                if (Callbacks.Input)
                    ShowPanel(PanelPage::Touch);
                break;
            case TouchDirectId:
            case TouchpadId:
                if (Id == TouchDirectId || RelativePointer)
                {
                    Release();
                    Trackpad = Id == TouchpadId;
                    DismissPanel();
                    if (SurfaceFocused())
                        SetPointerMode(!Trackpad);
                }
                break;
            default: {
                if (Page == PanelPage::Displays && Callbacks.ScreenScale && Id >= FirstScaleId &&
                    Id - FirstScaleId < ScreenScaleSteps.size() && IsWindowEnabled(Control(Id)))
                {
                    DismissPanel();
                    if (CanControl())
                        Callbacks.ScreenScale(ScreenScaleSteps[Id - FirstScaleId]);
                    break;
                }
                if (Page == PanelPage::Presets && Callbacks.QualityProfile &&
                    (Id == FirstQualityId || Id == FirstQualityId + 1))
                {
                    DismissPanel();
                    if (CanControl())
                        Callbacks.QualityProfile(
                            Id == FirstQualityId ? AutomaticQuality : CompatibilityQuality);
                    break;
                }
                if (Page == PanelPage::Presets && Callbacks.QuickQuality && Id >= FirstRateId &&
                    Id <= LastQualityId)
                {
                    const bool FrameRate = Id < FirstBitrateId;
                    const auto Value =
                        FrameRate ? FrameRates[Id - FirstRateId] : Bitrates[Id - FirstBitrateId];
                    if (FrameRate && Value <= MaxFps)
                    {
                        DismissPanel();
                        if (CanControl())
                            Callbacks.QuickQuality(Value, std::nullopt);
                    }
                    else if (!FrameRate && Value <= MaxBitrateMbps * 1000u && Value != ConfiguredKbps)
                    {
                        SendMessageW(Control(BitrateSliderId), TBM_SETPOS, TRUE, Value / 1000);
                        AdjustBitrate(TB_ENDTRACK);
                    }
                    break;
                }
                constexpr std::array Presets{VideoConfig{}, HighBitrate, Balanced, Compatible};
                if (Page == PanelPage::Presets && Id >= FirstQualityId &&
                    Id - FirstQualityId < Presets.size() && Callbacks.Quality)
                {
                    DismissPanel();
                    if (CanControl())
                        Callbacks.Quality(Presets[Id - FirstQualityId]);
                }
                break;
            }
            }
        }

        std::vector<HWND> Focusables() const
        {
            std::vector<HWND> Order;
            const auto Add = [&](HWND Target)
            {
                if (IsWindowVisible(Target) && IsWindowEnabled(Target))
                    Order.push_back(Target);
            };
            if (PanelOpen)
            {
                for (auto Id : {PanelBackId, DisplayId, QualityId, WindowId, AudioId, SecurityId,
                         PeripheralsId, ToolsId, FitId, MaximizeId, MuteId, VoiceMicId, ViewOnlyId, PrivacyBlankId,
                         ScreenshotId, RecordId, TrueColorId, DetachId,
                         SourceSizeId, LocalSizeId, ScreenSizesId, ModeListId, FilesId, ClipboardId, TouchId,
                         DetailsId, TouchDirectId, TouchpadId, DisplayListId, DisplayApplyId, ClipboardSendId,
                         ClipboardReadId, ClipboardSyncId, ReportModeId, ReportId, FirstQualityId,
                         FirstQualityId + 1, FirstQualityId + 2, FirstQualityId + 3, FollowRateId,
                         DisplayOptionsId, QualityOptionsId, FullscreenId, DisconnectId})
                    Add(Control(Id));
                for (unsigned Id = FirstRateId; Id <= LastQualityId; ++Id)
                    Add(Control(Id));
                Add(Control(BitrateSliderId));
                for (unsigned Index = 0; Index < ScreenScaleSteps.size(); ++Index)
                    Add(Control(FirstScaleId + Index));
            }
            else
            {
                Add(MenuButton);
                for (const auto Tab : TabButtons)
                    Add(Tab);
                Add(NewDisplay);
                Add(Retry);
                Add(Surface);
            }
            return Order;
        }

        bool Shortcut(UINT Message, WPARAM Key, LPARAM Flags)
        {
            const bool Down = Message == WM_KEYDOWN || Message == WM_SYSKEYDOWN;
            if (!Down && Message != WM_KEYUP && Message != WM_SYSKEYUP)
                return false;
            if (Key >= LocalKeys.size())
                return false;
            if (!Down)
            {
                if (!LocalKeys.test(Key))
                    return false;
                LocalKeys.reset(Key);
                return true;
            }
            if (LocalKeys.test(Key))
                return true;
            const bool OpenPanel = Preferences.PanelWithF8
                ? Key == VK_F8
                : Key == VK_HOME && GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) < 0;
            const bool ClosePanel = PanelOpen && Key == (Preferences.CloseWithF9 ? VK_F9 : VK_ESCAPE);
            const bool ExitFullscreen = Fullscreen && Key == (Preferences.ExitWithF10 ? VK_F10 : VK_ESCAPE);
            const bool CtrlAlt = GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) < 0;
            if (CtrlAlt && Key == VK_END && !(Flags & (1L << 30)) && Callbacks.SendSas &&
                Callbacks.SendSas())
            {
                LocalKeys.set(Key);
                return true;
            }
            const bool GameMouseKey = CtrlAlt && Key == 'M';
            const bool ScreenKey = CtrlAlt && Displays.size() > 1 && (Key == VK_LEFT || Key == VK_RIGHT);
            const bool FullscreenKey = Key == VK_F11 || (CtrlAlt && Key == 'F');
            if (!FullscreenKey && !ScreenKey && !OpenPanel && !ClosePanel && !ExitFullscreen && !GameMouseKey)
                return false;
            if (Flags & (1L << 30))
                return true;
            LocalKeys.set(Key);
            if (GameMouseKey)
                SetGameMouseLock(!GameMouseLocked);
            else if (ScreenKey)
                StepDisplay(Key == VK_LEFT ? -1 : 1);
            else if (ClosePanel)
                DismissPanel();
            else if (FullscreenKey || ExitFullscreen)
                ToggleFullscreen();
            else if (PanelOpen)
                DismissPanel();
            else
                ShowPanel(PanelPage::Menu);
            return true;
        }

        static LRESULT CALLBACK ControlProc(HWND Target, UINT Message, WPARAM WParam, LPARAM LParam, UINT_PTR,
            DWORD_PTR Ref)
        {
            auto& Self = *reinterpret_cast<State*>(Ref);
            const auto Lifetime = Self.shared_from_this();
            if (Message == WM_ERASEBKGND && (GetWindowLongPtrW(Target, GWL_STYLE) & BS_OWNERDRAW))
                return TRUE;
            if (Message == WM_MOUSEACTIVATE && Self.IsMenuPopup(GetParent(Target)))
                return MA_NOACTIVATE;
            if (Message == WM_NCHITTEST &&
                std::ranges::find(Self.CaptionButtons, Target) != Self.CaptionButtons.end())
                return HTTRANSPARENT;
            const auto Tab = static_cast<unsigned>(GetDlgCtrlID(Target)) - FirstTabId;
            if (Tab < Self.Displays.size() && Tab < MaxSessionDisplays)
            {
                if (Message == WM_LBUTTONDOWN && Self.CanControl())
                {
                    Self.DragDisplay = Self.Displays[Tab].Id;
                    Self.DragStart = {GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam)};
                    ClientToScreen(Target, &Self.DragStart);
                    SetFocus(Target);
                    SetCapture(Target);
                    return 0;
                }
                if (Message == WM_LBUTTONUP && Self.DragDisplay && GetCapture() == Target)
                {
                    const auto Id = std::exchange(Self.DragDisplay, 0u);
                    POINT Point{GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam)};
                    ClientToScreen(Target, &Point);
                    const auto Distance =
                        std::max(std::abs(Point.x - Self.DragStart.x), std::abs(Point.y - Self.DragStart.y));
                    ScreenToClient(Self.Window, &Point);
                    ReleaseCapture();
                    if (Self.DisplayStreams && Self.Callbacks.DetachDisplay && Self.Displays.size() > 1 &&
                        Distance >= Self.Scaled(10) && !PtInRect(&Self.TabBounds, Point) && Self.CanControl())
                    {
                        Self.DismissPanel();
                        Self.Callbacks.DetachDisplay(Id);
                    }
                    else if (PtInRect(&Self.TabBounds, Point))
                    {
                        RECT TabRc{};
                        GetClientRect(Target, &TabRc);
                        const int LocalX = GET_X_LPARAM(LParam);
                        const bool ClosableVirtual = Tab < Self.Displays.size() &&
                            Self.Displays[Tab].IsVirtual && !Self.Displays[Tab].Primary &&
                            Self.Callbacks.RemoveExtendedDisplay;
                        if (ClosableVirtual && LocalX >= TabRc.right - Self.Scaled(22))
                        {
                            Self.DismissPanel();
                            Self.Callbacks.RemoveExtendedDisplay();
                        }
                        else
                        {
                            Self.ChooseDisplay(Id);
                        }
                    }
                    return 0;
                }
                if (Message == WM_RBUTTONUP && Self.DisplayStreams && Self.Callbacks.DetachDisplay &&
                    Self.Displays.size() > 1 && Self.CanControl())
                {
                    const auto TargetId = Self.Displays[Tab].Id;
                    if (TargetId && TargetId != Self.Display)
                    {
                        Self.DismissPanel();
                        Self.Callbacks.DetachDisplay(TargetId);
                        return 0;
                    }
                }
                if (Message == WM_CAPTURECHANGED)
                    Self.DragDisplay = 0;
            }
            if (Self.Shortcut(Message, WParam, LParam))
                return 0;
            if (Message == WM_KEYDOWN && Self.PanelOpen)
            {
                const auto Id = static_cast<unsigned>(GetDlgCtrlID(Target));
                if (WParam == VK_RIGHT && MenuPage(Id) != PanelPage::Menu && IsWindowEnabled(Target))
                {
                    Self.ShowPanel(MenuPage(Id));
                    return 0;
                }
                if (WParam == VK_LEFT && Self.Page != PanelPage::Menu && Id != BitrateSliderId &&
                    Id != ReportId)
                {
                    const auto ParentId = MenuAction(Self.Page);
                    Self.ShowPanel(PanelPage::Menu);
                    Self.FocusLocal(Self.Control(ParentId));
                    return 0;
                }
                if (Id == ModeListId && WParam == VK_RETURN)
                {
                    Self.ChooseScreenMode();
                    return 0;
                }
                if (Id == DisplayListId && WParam == VK_RETURN)
                {
                    Self.Command(DisplayApplyId);
                    return 0;
                }
            }
            if (Message == WM_KEYDOWN && WParam == VK_TAB && Target != Self.Surface)
            {
                auto Order = Self.Focusables();
                auto Found = std::ranges::find(Order, Target);
                if (Found != Order.end())
                {
                    if (GetKeyState(VK_SHIFT) < 0)
                        SetFocus(Found == Order.begin() ? Order.back() : *std::prev(Found));
                    else
                        SetFocus(std::next(Found) == Order.end() ? Order.front() : *std::next(Found));
                }
                return 0;
            }
            if (Message == WM_KEYDOWN && WParam == VK_ESCAPE && Self.PanelOpen)
            {
                Self.DismissPanel();
                return 0;
            }
            if (Message == WM_KEYDOWN && WParam == VK_RETURN &&
                (GetWindowLongPtrW(Target, GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW &&
                IsWindowEnabled(Target))
            {
                SendMessageW(Target, BM_CLICK, 0, 0);
                return 0;
            }
            if (Message == WM_MOUSEWHEEL && Target == Self.Report)
            {
                Self.ScrollReport(GET_WHEEL_DELTA_WPARAM(WParam));
                return 0;
            }
            if (Message == WM_MOUSEMOVE && Self.IsMenuPopup(GetParent(Target)) &&
                !(WParam & (MK_LBUTTON | MK_RBUTTON)))
            {
                POINT Pointer{GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam)};
                ClientToScreen(Target, &Pointer);
                const HWND Container = GetParent(Target);
                if (Container == Self.Panel)
                    Self.HoverMenuRow(static_cast<unsigned>(GetDlgCtrlID(Target)), Pointer);
                else if (Container == Self.SubPanel)
                    Self.HoverSubmenuRow(static_cast<unsigned>(GetDlgCtrlID(Target)), Pointer);
                else if (Container == Self.LeafPanel)
                    Self.StopLeafHover();
            }
            if (Message == WM_LBUTTONUP && Target == Self.Control(DisplayListId) &&
                Self.Page == PanelPage::Displays)
            {
                const auto Item = SendMessageW(Target, LB_ITEMFROMPOINT, 0, LParam);
                const auto Result = DefSubclassProc(Target, Message, WParam, LParam);
                if (!HIWORD(Item) && SendMessageW(Target, LB_SETCURSEL, LOWORD(Item), 0) != LB_ERR)
                    Self.Command(DisplayApplyId);
                return Result;
            }
            if (Message == WM_MOUSEMOVE && Self.HoveredButton != Target &&
                (GetWindowLongPtrW(Target, GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW)
            {
                const HWND Previous = std::exchange(Self.HoveredButton, Target);
                if (Previous)
                    InvalidateRect(Previous, nullptr, FALSE);
                InvalidateRect(Target, nullptr, FALSE);
                TRACKMOUSEEVENT Leave{sizeof(Leave), TME_LEAVE, Target, 0};
                TrackMouseEvent(&Leave);
            }
            else if (Message == WM_MOUSELEAVE && Self.HoveredButton == Target)
            {
                Self.HoveredButton = nullptr;
                InvalidateRect(Target, nullptr, FALSE);
            }
            if (Message == WM_NCDESTROY)
                RemoveWindowSubclass(Target, ControlProc, 1);
            return DefSubclassProc(Target, Message, WParam, LParam);
        }

        static LRESULT CALLBACK RendererProc(HWND Hwnd, UINT Message, WPARAM WParam, LPARAM LParam)
        {
            if (Message == WM_ERASEBKGND)
                return TRUE;
            return DefWindowProcW(Hwnd, Message, WParam, LParam);
        }

        static LRESULT CALLBACK ScreenProc(HWND Hwnd, UINT Message, WPARAM WParam, LPARAM LParam)
        {
            if (Message == WM_NCCREATE)
            {
                const auto* Create = reinterpret_cast<CREATESTRUCTW*>(LParam);
                SetWindowLongPtrW(Hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(Create->lpCreateParams));
            }
            auto* Self = reinterpret_cast<State*>(GetWindowLongPtrW(Hwnd, GWLP_USERDATA));
            if (!Self)
                return DefWindowProcW(Hwnd, Message, WParam, LParam);
            const auto Lifetime = Self->shared_from_this();
            switch (Message)
            {
            case WM_INPUTLANGCHANGE:
                ImmAssociateContextEx(Hwnd, nullptr, 0);
                return 0;
            case WM_IME_SETCONTEXT:
            case WM_IME_STARTCOMPOSITION:
            case WM_IME_COMPOSITION:
            case WM_IME_ENDCOMPOSITION:
            case WM_IME_CHAR:
                return 0;
            case WM_MOUSEACTIVATE:
                return MA_ACTIVATE;
            case WM_NCHITTEST:
                if (Self->IntegratedFrame && !Self->Fullscreen &&
                    Self->CaptionHit({GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam)}) != HTCLIENT)
                    return HTTRANSPARENT;
                break;
            case WM_POINTERDOWN:
            case WM_POINTERUPDATE:
            case WM_POINTERUP:
                if (Self->HandleTouch(Message, WParam))
                    return 0;
                break;
            case WM_POINTERCAPTURECHANGED:
                if (Self->Touch.Contains(GET_POINTERID_WPARAM(WParam)))
                {
                    Self->Release();
                    return 0;
                }
                break;
            case WM_POINTERLEAVE:
                if (!IS_POINTER_INRANGE_WPARAM(WParam) && Self->Touch.Contains(GET_POINTERID_WPARAM(WParam)))
                {
                    Self->Release();
                    return 0;
                }
                break;
            case WM_SETCURSOR:
                if (LOWORD(LParam) == HTCLIENT && (Self->LastInputTouch || Self->GameMouseLocked) &&
                    !Self->PanelOpen)
                {
                    SetCursor(nullptr);
                    return TRUE;
                }
                break;
            case WM_INPUT:
                if (Self->GameMouseLocked)
                {
                    Self->HandleRawMouseInput(LParam);
                    return 0;
                }
                break;
            case WM_CAPTURECHANGED:
                if (Self->Captured.any())
                    Self->Release();
                return 0;
            case WM_KILLFOCUS:
            case WM_CANCELMODE:
                Self->Release();
                return 0;
            case WM_MOUSEMOVE:
                if (Self->GameMouseLocked)
                    return 0;
                if (Self->IgnoreMouseMessage())
                    return 0;
                if (Self->RevealAtTop(WParam, LParam))
                    return 0;
                if (Self->VideoInputAllowed())
                {
                    Self->SetPointerMode(false);
                    if (auto Point =
                            Self->Position(GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam), Self->Captured.any()))
                    {
                        // 1000Hz (1ms) 即时发送 + 零定时器 PostMessage 合并：既防 8000Hz 电竞鼠泛洪，又彻底消除 15.6ms 定时卡顿。
                        Self->PendingMove = Point;
                        if (Clock::now() - Self->LastMoveEmit >= std::chrono::milliseconds(1))
                            Self->FlushMove();
                        else
                            Self->ScheduleMove();
                    }
                }
                return 0;
            case WM_LBUTTONDOWN:
            case WM_LBUTTONDBLCLK:
            case WM_LBUTTONUP:
            case WM_RBUTTONDOWN:
            case WM_RBUTTONDBLCLK:
            case WM_RBUTTONUP:
            case WM_MBUTTONDOWN:
            case WM_MBUTTONDBLCLK:
            case WM_MBUTTONUP:
            case WM_XBUTTONDOWN:
            case WM_XBUTTONDBLCLK:
            case WM_XBUTTONUP: {
                if (Self->IgnoreMouseMessage())
                    return 0;
                const bool Down = Message != WM_LBUTTONUP && Message != WM_RBUTTONUP &&
                    Message != WM_MBUTTONUP && Message != WM_XBUTTONUP;
                const bool Extra =
                    Message == WM_XBUTTONDOWN || Message == WM_XBUTTONDBLCLK || Message == WM_XBUTTONUP;
                unsigned Button = 1;
                if (Message == WM_RBUTTONDOWN || Message == WM_RBUTTONDBLCLK || Message == WM_RBUTTONUP)
                    Button = 2;
                if (Message == WM_MBUTTONDOWN || Message == WM_MBUTTONDBLCLK || Message == WM_MBUTTONUP)
                    Button = 3;
                if (Extra)
                    Button = GET_XBUTTON_WPARAM(WParam) == XBUTTON1 ? 4 : 5;
                if (Down && Self->PanelOpen)
                    Self->DismissPanel();
                if (Self->VideoInputAllowed())
                {
                    if (Self->GameMouseLocked)
                    {
                        if (Down && !Self->Captured.test(Button))
                        {
                            SetFocus(Hwnd);
                            if (!Self->VideoInputAllowed())
                                return 0;
                            Self->Captured.set(Button);
                            Self->Emit({InputKind::Button, static_cast<std::uint16_t>(Button), 1});
                        }
                        else if (!Down && Self->Captured.test(Button))
                        {
                            Self->Captured.reset(Button);
                            Self->Emit({InputKind::Button, static_cast<std::uint16_t>(Button), 0});
                        }
                        return Extra ? TRUE : 0;
                    }
                    Self->SetPointerMode(false);
                    const auto Point = Self->Position(GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam),
                        !Down && Self->Captured.test(Button));
                    if (Down && Point && !Self->Captured.test(Button))
                    {
                        SetFocus(Hwnd);
                        if (!Self->VideoInputAllowed())
                            return 0;
                        if (GetCapture() != Hwnd)
                            SetCapture(Hwnd);
                        if (GetCapture() != Hwnd || !Self->VideoInputAllowed())
                            return 0;
                        Self->PendingMove = Point;
                        Self->Captured.set(Button);
                        Self->SendOrdered({InputKind::Button, static_cast<std::uint16_t>(Button), 1});
                    }
                    else if (!Down && Self->Captured.test(Button))
                    {
                        if (Point)
                            Self->PendingMove = Point;
                        Self->Captured.reset(Button);
                        Self->SendOrdered({InputKind::Button, static_cast<std::uint16_t>(Button), 0});
                        if (Self->Captured.none() && GetCapture() == Hwnd)
                            ReleaseCapture();
                    }
                }
                return Extra ? TRUE : 0;
            }
            case WM_MOUSEWHEEL:
            case WM_MOUSEHWHEEL:
                Self->HandleWheel(Message, WParam, LParam);
                return 0;
            case WM_KEYDOWN:
            case WM_SYSKEYDOWN:
            case WM_KEYUP:
            case WM_SYSKEYUP: {
                const bool Down = Message == WM_KEYDOWN || Message == WM_SYSKEYDOWN;
                if (Self->Shortcut(Message, WParam, LParam))
                    return 0;
                if (Self->SurfaceFocused())
                {
                    const auto Scan = static_cast<std::uint16_t>((LParam >> 16) & 0x7f);
                    const bool Extended = (LParam & (1L << 24)) != 0;
                    const auto Index = Scan + (Extended ? 128 : 0);
                    if (Scan && (Self->PressedKeys.test(Index) || (Down && !(LParam & (1L << 30)))))
                    {
                        Self->PressedKeys.set(Index, Down);
                        Self->SendOrdered({InputKind::Key, Scan,
                            static_cast<std::uint16_t>((Down ? 1 : 0) | (Extended ? 2 : 0))});
                    }
                }
                return 0;
            }
            case WM_CHAR:
            case WM_SYSCHAR:
                return 0;
            }
            return DefWindowProcW(Hwnd, Message, WParam, LParam);
        }

        static LRESULT CALLBACK ModeScrollProc(HWND Hwnd, UINT Message, WPARAM WParam, LPARAM LParam)
        {
            if (Message == WM_NCCREATE)
            {
                const auto* Create = reinterpret_cast<CREATESTRUCTW*>(LParam);
                SetWindowLongPtrW(Hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(Create->lpCreateParams));
                return TRUE;
            }
            auto* State = reinterpret_cast<SessionWindow::State*>(GetWindowLongPtrW(Hwnd, GWLP_USERDATA));
            if (!State)
                return DefWindowProcW(Hwnd, Message, WParam, LParam);
            const auto Lifetime = State->shared_from_this();
            switch (Message)
            {
            case WM_MOUSEACTIVATE:
                return MA_NOACTIVATE;
            case WM_ACTIVATE:
                if (State && LOWORD(WParam) == WA_INACTIVE)
                {
                    const HWND Other = reinterpret_cast<HWND>(LParam);
                    if (Other != State->Window && !State->IsMenuPopup(Other) &&
                        !State->IsToolPopup(Other))
                    {
                        State->DismissPanel(false);
                    }
                }
                return 0;
            case WM_ERASEBKGND:
                return TRUE;
            case WM_PAINT: {
                PAINTSTRUCT Ps{};
                const HDC Dc = BeginPaint(Hwnd, &Ps);
                RECT Rc{};
                GetClientRect(Hwnd, &Rc);
                State->PaintModeScroll(Dc, std::max(1L, Rc.right - Rc.left), std::max(1L, Rc.bottom - Rc.top));
                EndPaint(Hwnd, &Ps);
                return 0;
            }
            case WM_MOUSEWHEEL: {
                const int Delta = GET_WHEEL_DELTA_WPARAM(WParam);
                const int Step = State->ModeRowHeight() * 2;
                const int Before = State->ModeScrollY;
                State->ModeScrollY -= MulDiv(Delta, Step, WHEEL_DELTA);
                State->ClampModeScroll();
                if (State->ModeScrollY != Before)
                    InvalidateRect(Hwnd, nullptr, FALSE);
                return 0;
            }
            case WM_MOUSEMOVE: {
                State->StopLeafHover();
                RECT Rc{};
                GetClientRect(Hwnd, &Rc);
                const int W = Rc.right - Rc.left, H = Rc.bottom - Rc.top;
                const int X = GET_X_LPARAM(LParam), Y = GET_Y_LPARAM(LParam);
                if (State->ModeThumbDragging)
                {
                    const int MaxScroll = State->ModeMaxScroll();
                    const RECT Thumb = State->ModeThumbRect(W, H);
                    const int TrackH = std::max(1, H - 2 * State->Scaled(4) - static_cast<int>(Thumb.bottom - Thumb.top));
                    const int Dy = Y - State->ModeThumbDragStartY;
                    State->ModeScrollY = State->ModeThumbDragStartScroll + MulDiv(Dy, MaxScroll, TrackH);
                    State->ClampModeScroll();
                    InvalidateRect(Hwnd, nullptr, FALSE);
                    return 0;
                }
                const bool OnBar = State->ModeMaxScroll() > 0 && X >= W - State->Scaled(12);
                const int RowH = State->ModeRowHeight();
                const int Idx = OnBar ? -1 : (Y + State->ModeScrollY) / RowH;
                const int ValidIdx = (Idx >= 0 && static_cast<std::size_t>(Idx) < State->SortedModes.size()) ? Idx : -1;
                if (ValidIdx != State->ModeHoverIdx || OnBar != State->ModeScrollbarHover)
                {
                    State->ModeHoverIdx = ValidIdx;
                    State->ModeScrollbarHover = OnBar;
                    InvalidateRect(Hwnd, nullptr, FALSE);
                }
                TRACKMOUSEEVENT Leave{sizeof(Leave), TME_LEAVE, Hwnd, 0};
                TrackMouseEvent(&Leave);
                return 0;
            }
            case WM_MOUSELEAVE:
                if (State->ModeHoverIdx != -1 || State->ModeScrollbarHover)
                {
                    State->ModeHoverIdx = -1;
                    State->ModeScrollbarHover = false;
                    InvalidateRect(Hwnd, nullptr, FALSE);
                }
                return 0;
            case WM_LBUTTONDOWN: {
                RECT Rc{};
                GetClientRect(Hwnd, &Rc);
                const int W = Rc.right - Rc.left;
                const int X = GET_X_LPARAM(LParam), Y = GET_Y_LPARAM(LParam);
                if (State->ModeMaxScroll() > 0 && X >= W - State->Scaled(12))
                {
                    State->ModeThumbDragging = true;
                    State->ModeThumbDragStartY = Y;
                    State->ModeThumbDragStartScroll = State->ModeScrollY;
                    SetCapture(Hwnd);
                    InvalidateRect(Hwnd, nullptr, FALSE);
                    return 0;
                }
                return 0;
            }
            case WM_LBUTTONUP: {
                if (State->ModeThumbDragging)
                {
                    State->ModeThumbDragging = false;
                    ReleaseCapture();
                    InvalidateRect(Hwnd, nullptr, FALSE);
                    return 0;
                }
                RECT Rc{};
                GetClientRect(Hwnd, &Rc);
                const int W = Rc.right - Rc.left;
                const int X = GET_X_LPARAM(LParam), Y = GET_Y_LPARAM(LParam);
                if (State->ModeMaxScroll() > 0 && X >= W - State->Scaled(12))
                    return 0;
                const int Idx = (Y + State->ModeScrollY) / State->ModeRowHeight();
                if (Idx >= 0 && static_cast<std::size_t>(Idx) < State->SortedModes.size())
                    State->ChooseScreenMode(Idx);
                return 0;
            }
            case WM_CAPTURECHANGED:
                State->ModeThumbDragging = false;
                return 0;
            }
            return DefWindowProcW(Hwnd, Message, WParam, LParam);
        }

        static LRESULT CALLBACK PanelProc(HWND Hwnd, UINT Message, WPARAM WParam, LPARAM LParam)
        {
            if (Message == WM_NCCREATE)
            {
                const auto* Create = reinterpret_cast<CREATESTRUCTW*>(LParam);
                SetWindowLongPtrW(Hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(Create->lpCreateParams));
                return TRUE;
            }
            auto* State = reinterpret_cast<SessionWindow::State*>(GetWindowLongPtrW(Hwnd, GWLP_USERDATA));
            const HWND Owner = State ? State->Window : GetWindow(Hwnd, GW_OWNER);
            switch (Message)
            {
            case WM_MOUSEACTIVATE:
                return MA_NOACTIVATE;
            case WM_ACTIVATE:
                if (State && LOWORD(WParam) == WA_INACTIVE)
                {
                    const HWND Other = reinterpret_cast<HWND>(LParam);
                    if (Other != State->Window && !State->IsMenuPopup(Other) &&
                        !State->IsToolPopup(Other))
                    {
                        State->DismissPanel(false);
                    }
                }
                return 0;
            case WM_NOTIFY:
                if (const auto* Notice = reinterpret_cast<const NMHDR*>(LParam);
                    State && Notice && Notice->code == NM_CUSTOMDRAW && Notice->idFrom == BitrateSliderId)
                    return State->DrawBitrateSlider(*reinterpret_cast<const NMCUSTOMDRAW*>(Notice));
                break;
            case WM_HSCROLL:
                if (State && reinterpret_cast<HWND>(LParam) == State->Control(BitrateSliderId))
                {
                    State->AdjustBitrate(LOWORD(WParam));
                    return 0;
                }
                break;
            case WM_CTLCOLORSTATIC:
            case WM_CTLCOLOREDIT:
            case WM_CTLCOLORLISTBOX:
            case WM_COMMAND:
            case WM_DRAWITEM:
                if (Owner)
                    return SendMessageW(Owner, Message, WParam, LParam);
                break;
            case WM_ERASEBKGND:
                if (State)
                {
                    const auto Dc = reinterpret_cast<HDC>(WParam);
                    RECT Area{};
                    GetClientRect(Hwnd, &Area);
                    if (State->PopupGlassActive())
                    {
                        // 清空为 alpha=0 黑底以完整透出 DWM Win11 Acrylic 亚克力材质
                        FillRect(Dc, &Area, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
                    }
                    else
                    {
                        detail::Fill(Dc, Area, State->Colors.Field);
                    }
                    // 仅在 1 级菜单的「全屏」上方绘制 1px 柔和分组细线
                    if (Hwnd == State->Panel)
                    {
                        if (const auto FullscreenBtn = State->Control(FullscreenId);
                            FullscreenBtn && IsWindowVisible(FullscreenBtn))
                        {
                            RECT BtnRect{};
                            if (GetWindowRect(FullscreenBtn, &BtnRect))
                            {
                                MapWindowPoints(nullptr, Hwnd, reinterpret_cast<LPPOINT>(&BtnRect), 2);
                                const int SepY = BtnRect.top - State->Scaled(4);
                                const int W = Area.right - Area.left;
                                detail::GlassSurface LineSurf(Dc, W, 2, State->PopupGlassActive(), State->Colors.Field);
                                RECT Line{State->Scaled(12), 0, W - State->Scaled(12), 1};
                                LineSurf.FillRoundRect(Line, 0.0f,
                                    State->DarkTheme ? RGB(255, 255, 255) : RGB(0, 0, 0),
                                    State->DarkTheme ? 28 : 20);
                                LineSurf.BlitTo(Dc, 0, SepY);
                            }
                        }
                    }
                    return TRUE;
                }
                break;
            case WM_MOUSEMOVE:
                if (State)
                {
                    if (Hwnd == State->SubPanel)
                        State->StopSubmenuHover();
                    else if (Hwnd == State->LeafPanel)
                        State->StopLeafHover();
                }
                break;
            }
            return DefWindowProcW(Hwnd, Message, WParam, LParam);
        }

        static LRESULT CALLBACK WindowProc(HWND Hwnd, UINT Message, WPARAM WParam, LPARAM LParam)
        {
            if (Message == WM_NCCREATE)
            {
                const auto* Create = reinterpret_cast<CREATESTRUCTW*>(LParam);
                auto* State = static_cast<SessionWindow::State*>(Create->lpCreateParams);
                State->Window = Hwnd;
                SetWindowLongPtrW(Hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(State));
            }
            auto* State = reinterpret_cast<SessionWindow::State*>(GetWindowLongPtrW(Hwnd, GWLP_USERDATA));
            if (!State)
                return DefWindowProcW(Hwnd, Message, WParam, LParam);
            const auto Lifetime = State->shared_from_this();
            switch (Message)
            {
            case WM_NCCALCSIZE:
                if (State->IntegratedFrame && !State->Fullscreen)
                {
                    auto* Area = WParam ? &reinterpret_cast<NCCALCSIZE_PARAMS*>(LParam)->rgrc[0]
                                        : reinterpret_cast<RECT*>(LParam);
                    MONITORINFO Monitor{sizeof(Monitor)};
                    RECT Work{};
                    if (IsZoomed(Hwnd) &&
                        GetMonitorInfoW(MonitorFromRect(Area, MONITOR_DEFAULTTONEAREST), &Monitor) &&
                        IntersectRect(&Work, Area, &Monitor.rcWork))
                        *Area = Work;
                    return 0;
                }
                break;
            case WM_NCHITTEST:
                if (State->IntegratedFrame && !State->Fullscreen)
                    return State->CaptionHit({GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam)});
                break;
            case WM_NCMOUSEMOVE:
                if (State->IntegratedFrame && !State->Fullscreen)
                {
                    State->SetCaptionHover(WParam);
                    TRACKMOUSEEVENT Track{sizeof(Track), TME_LEAVE | TME_NONCLIENT, Hwnd, 0};
                    TrackMouseEvent(&Track);
                }
                break;
            case WM_NCMOUSELEAVE:
                State->SetCaptionHover(HTNOWHERE);
                break;
            case WM_NCLBUTTONDOWN:
                if (State->IntegratedFrame && !State->Fullscreen && State->CaptionButton(WParam))
                {
                    State->CaptionPress = WParam;
                    State->SetCaptionHover(WParam);
                    SetCapture(Hwnd);
                    return 0;
                }
                break;
            case WM_NCLBUTTONDBLCLK:
                if (State->IntegratedFrame && !State->Fullscreen && State->CaptionButton(WParam))
                    return 0;
                break;
            case WM_CAPTURECHANGED:
                if (std::exchange(State->CaptionPress, HTNOWHERE) != HTNOWHERE)
                    State->SetCaptionHover(HTNOWHERE);
                break;
            case WM_ENTERSIZEMOVE:
                State->InitialFitPending = false;
                State->MovingWindow = true;
                if (State->PanelOpen)
                    State->DismissPanel(false);
                State->Release();
                break;
            case WM_EXITSIZEMOVE:
                State->MovingWindow = false;
                State->SyncHiddenEmbeddedRendererSizes();
                if (!State->PanelOpen && !State->ExternalPanelOpen)
                    State->FocusLocal(State->Surface);
                break;
            case WM_MOUSEMOVE:
            case WM_LBUTTONUP:
                if (State->CaptionPress != HTNOWHERE)
                {
                    POINT Point{GET_X_LPARAM(LParam), GET_Y_LPARAM(LParam)};
                    ClientToScreen(Hwnd, &Point);
                    const auto Hit = State->CaptionHit(Point);
                    State->SetCaptionHover(Hit);
                    if (Message == WM_LBUTTONUP)
                    {
                        const auto Press = std::exchange(State->CaptionPress, HTNOWHERE);
                        ReleaseCapture();
                        if (Press == Hit)
                            State->RunCaptionButton(Hit);
                    }
                    return 0;
                }
                if (Message == WM_MOUSEMOVE && State->RevealAtTop(WParam, LParam))
                    return 0;
                break;
            case WM_MOUSEWHEEL:
            case WM_MOUSEHWHEEL:
                if (State->HandleWheel(Message, WParam, LParam))
                    return 0;
                break;
            case WM_KEYDOWN:
            case WM_SYSKEYDOWN:
            case WM_KEYUP:
            case WM_SYSKEYUP:
                if (State->Shortcut(Message, WParam, LParam))
                    return 0;
                break;
            case FlushMouseMessage:
                State->OnMoveMessage(WParam);
                return 0;
            case OpenSessionOptionsMessage:
                State->OpenSessionOptions(static_cast<unsigned>(WParam), static_cast<std::uint64_t>(LParam));
                return 0;
            case WM_TIMER:
                if (WParam == CaptionTimer)
                {
                    if (!State->Fullscreen)
                        State->UpdateCaptionText();
                    return 0;
                }
                if (WParam == SubmenuHoverTimer)
                {
                    State->CommitSubmenuHover();
                    return 0;
                }
                if (WParam == LeafHoverTimer)
                {
                    State->CommitLeafHover();
                    return 0;
                }
                if (WParam == FullscreenDockTimer)
                {
                    State->ExpireDock();
                    return 0;
                }
                if (WParam == MoveFlushTimer)
                {
                    State->FlushMove();
                    return 0;
                }
                break;
            case WM_CANCELMODE:
                State->CaptionPress = HTNOWHERE;
                State->SetCaptionHover(HTNOWHERE);
                State->Release();
                break;
            case WM_ENABLE:
                if (!WParam)
                {
                    State->Release();
                    State->DismissPanel(false);
                }
                break;
            case WM_DROPFILES: {
                const auto Drop = reinterpret_cast<HDROP>(WParam);
                if (State->Ready && State->Callbacks.DropFile)
                {
                    const UINT Count = DragQueryFileW(Drop, 0xFFFFFFFFu, nullptr, 0);
                    for (UINT Index = 0; Index < Count; ++Index)
                    {
                        const UINT Chars = DragQueryFileW(Drop, Index, nullptr, 0);
                        if (!Chars)
                            continue;
                        std::wstring Path(Chars, L'\0');
                        if (DragQueryFileW(Drop, Index, Path.data(), Chars + 1))
                        {
                            std::error_code Err;
                            if (std::filesystem::is_regular_file(Path, Err))
                                State->Callbacks.DropFile(std::filesystem::path(std::move(Path)));
                        }
                    }
                }
                DragFinish(Drop);
                return 0;
            }
            case WM_GETMINMAXINFO:
                reinterpret_cast<MINMAXINFO*>(LParam)->ptMinTrackSize = {State->Scaled(400),
                    State->Scaled(410)};
                return 0;
            case WM_SIZE:
                if (!State->Fullscreen && (WParam == SIZE_MAXIMIZED || WParam == SIZE_MINIMIZED))
                    State->InitialFitPending = false;
                if (State->Renderer)
                    State->Layout();
                if (WParam == SIZE_MAXIMIZED || WParam == SIZE_RESTORED)
                    State->SyncHiddenEmbeddedRendererSizes();
                if (WParam == SIZE_MINIMIZED)
                {
                    State->DismissPanel(false);
                    State->Release();
                }
                return 0;
            case WM_DPICHANGED: {
                State->RefreshCachedDpi();
                const auto* Rect = reinterpret_cast<RECT*>(LParam);
                SetWindowPos(Hwnd, nullptr, Rect->left, Rect->top, Rect->right - Rect->left,
                    Rect->bottom - Rect->top, SWP_NOZORDER | SWP_NOACTIVATE);
                if (State->Surface)
                {
                    State->ApplyCaptionFrame();
                    State->ApplyFont();
                    State->Layout();
                    State->SyncHiddenEmbeddedRendererSizes();
                }
                return 0;
            }
            case WM_DISPLAYCHANGE:
                State->CachedLocalMonitor = nullptr;
                break;
            case WM_SETTINGCHANGE:
            case WM_SYSCOLORCHANGE:
            case WM_DWMCOLORIZATIONCOLORCHANGED:
            case WM_THEMECHANGED:
                State->ApplyTheme();
                break;
            case WM_CTLCOLORSTATIC:
            case WM_CTLCOLOREDIT:
            case WM_CTLCOLORLISTBOX: {
                const auto Dc = reinterpret_cast<HDC>(WParam);
                const auto Target = reinterpret_cast<HWND>(LParam);
                if (Message == WM_CTLCOLORSTATIC && State->MicaActive && !State->Fullscreen &&
                    (Target == State->Status || Target == State->MetricsLabel))
                {
                    SetBkMode(Dc, TRANSPARENT);
                    return reinterpret_cast<LRESULT>(GetStockObject(NULL_BRUSH));
                }
                const auto& Colors = State->Colors;
                const auto Fill = GetParent(Target) == State->Panel ? Colors.Field
                    : Target == State->Notice                       ? Colors.Canvas
                                                                    : Colors.Chrome;
                SetBkColor(Dc, Fill);
                SetTextColor(Dc,
                    Target == State->Status || Target == State->Control(ChoiceNoteId) ||
                            Target == State->Control(RateTitleId) || Target == State->Control(BitrateTitleId)
                        ? Colors.Muted
                        : Colors.Text);
                SetDCBrushColor(Dc, Fill);
                return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
            }
            case WM_DRAWITEM:
                if (WParam == StatusId)
                {
                    State->DrawCaptionStatus(*reinterpret_cast<const DRAWITEMSTRUCT*>(LParam));
                    return TRUE;
                }
                if (WParam == MetricsId)
                {
                    State->DrawCaptionMetrics(*reinterpret_cast<const DRAWITEMSTRUCT*>(LParam));
                    return TRUE;
                }
                if (WParam == NoticeId)
                {
                    State->DrawNotice(*reinterpret_cast<const DRAWITEMSTRUCT*>(LParam));
                    return TRUE;
                }
                if (WParam == TransitionStillId)
                {
                    State->DrawTransitionStill(*reinterpret_cast<const DRAWITEMSTRUCT*>(LParam));
                    return TRUE;
                }
                if (WParam == DisplayListId)
                {
                    State->DrawDisplay(*reinterpret_cast<const DRAWITEMSTRUCT*>(LParam));
                    return TRUE;
                }
                if (WParam == RateTitleId || WParam == BitrateTitleId || WParam == ScaleTitleId ||
                    WParam == SubmenuTitleId || WParam == ChoiceNoteId)
                {
                    State->DrawPopupLabel(*reinterpret_cast<const DRAWITEMSTRUCT*>(LParam));
                    return TRUE;
                }
                if (WParam == ModeListId)
                {
                    State->DrawScreenMode(*reinterpret_cast<const DRAWITEMSTRUCT*>(LParam));
                    return TRUE;
                }
                if (WParam == ChartId)
                {
                    const auto& Item = *reinterpret_cast<const DRAWITEMSTRUCT*>(LParam);
                    State->Performance.DrawDashboard(State->SubPanel ? State->SubPanel : Hwnd, Item.hDC, Item.rcItem,
                        GetDpiForWindow(Hwnd), State->Font, State->SmallFont, State->HeadingFont, State->Colors,
                        State->DarkTheme, State->DeviceName, State->LastStatus, State->VideoWidth,
                        State->VideoHeight);
                    return TRUE;
                }
                if (State->DrawButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(LParam)))
                    return TRUE;
                break;
            case WM_ERASEBKGND: {
                RECT Area{};
                GetClientRect(Hwnd, &Area);
                const auto Dc = reinterpret_cast<HDC>(WParam);
                const auto& Colors = State->Colors;
                if (State->MicaActive && !State->Fullscreen)
                {
                    RECT TopBar{Area.left, Area.top, Area.right,
                        std::min(Area.bottom, static_cast<LONG>(State->Scaled(CaptionHeight)))};
                    FillRect(Dc, &TopBar, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
                    RECT Body{Area.left, TopBar.bottom, Area.right, Area.bottom};
                    if (Body.bottom > Body.top)
                        detail::Fill(Dc, Body, Colors.Chrome);
                }
                else
                {
                    detail::Fill(Dc, Area, Colors.Chrome);
                }
                if (State->CanRetry)
                    detail::RoundedBox(Dc, State->StageBounds, State->Scaled(12), Colors.Canvas, Colors.Edge);
                return TRUE;
            }
            case WM_ACTIVATE:
                if (LOWORD(WParam) == WA_INACTIVE)
                {
                    const HWND Other = reinterpret_cast<HWND>(LParam);
                    if (State->IsMenuPopup(Other) || State->IsToolPopup(Other))
                        return 0;
                    State->LocalKeys.reset();
                    State->Release();
                    if (!State->ToolPane)
                        State->DismissPanel(false);
                }
                else
                    State->FocusVideoOrRetry();
                return 0;
            case WM_SETFOCUS:
                State->FocusVideoOrRetry();
                return 0;
            case WM_COMMAND:
                if (HIWORD(WParam) == BN_CLICKED)
                    State->Command(LOWORD(WParam));
                return 0;
            case WM_CLOSE:
                State->RequestClose();
                return 0;
            case WM_NCDESTROY:
                SetWindowLongPtrW(Hwnd, GWLP_USERDATA, 0);
                State->MovePosted = false;
                State->Renderer = nullptr;
                State->ToolPane = nullptr;
                State->Surface = nullptr;
                State->Panel = nullptr;
                State->Window = nullptr;
                break;
            }
            return DefWindowProcW(Hwnd, Message, WParam, LParam);
        }
    };

    SessionWindow::SessionWindow(SessionCallbacks Callbacks)
        : Implementation(std::make_shared<State>(std::move(Callbacks)))
    {
    }

    SessionWindow::~SessionWindow()
    {
        Close();
    }

    void SessionWindow::Create(std::wstring_view Title, void* Icon)
    {
        static std::once_flag Registered;
        const auto Instance = GetModuleHandleW(nullptr);
        std::call_once(Registered,
            [Instance]
            {
                const INITCOMMONCONTROLSEX Common{sizeof(Common), ICC_BAR_CLASSES};
                InitCommonControlsEx(&Common);
                WNDCLASSW Setup{};
                Setup.hInstance = Instance;
                Setup.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
                Setup.hbrBackground = nullptr;
                Setup.lpszClassName = SessionClass;
                Setup.lpfnWndProc = State::WindowProc;
                if (!RegisterClassW(&Setup))
                    throw std::runtime_error("cannot register session window");
                Setup.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
                Setup.style = CS_DBLCLKS;
                Setup.lpszClassName = ScreenClass;
                Setup.lpfnWndProc = State::ScreenProc;
                if (!RegisterClassW(&Setup))
                    throw std::runtime_error("cannot register video surface");
                Setup.style = 0;
                Setup.hbrBackground = nullptr;
                Setup.lpszClassName = RendererClass;
                Setup.lpfnWndProc = State::RendererProc;
                if (!RegisterClassW(&Setup))
                    throw std::runtime_error("cannot register video renderer");
                Setup.hbrBackground = nullptr;
                Setup.lpszClassName = PanelClass;
                Setup.lpfnWndProc = State::PanelProc;
                if (!RegisterClassW(&Setup))
                    throw std::runtime_error("cannot register session panel");
                Setup.lpszClassName = ModeScrollClass;
                Setup.lpfnWndProc = State::ModeScrollProc;
                if (!RegisterClassW(&Setup))
                    throw std::runtime_error("cannot register screen mode list");
            });
        auto& S = *Implementation;
        const auto Name = std::wstring(Title);
        constexpr std::wstring_view Prefix = L"LanRemote · ";
        const auto DeviceTitle = Title.starts_with(Prefix) ? Title.substr(Prefix.size()) : Title;
        S.DeviceName = DeviceTitle.empty() ? L"远端设备" : DeviceTitle;
        S.InitialFitPending = true;
        S.ConnectedSince.reset();
        S.InitialSourceWidth = S.InitialSourceHeight = 0;
        if (!CreateWindowExW(0, SessionClass, Name.c_str(), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                CW_USEDEFAULT, CW_USEDEFAULT, 1100, 690, nullptr, nullptr, Instance, &S))
        {
            throw std::runtime_error("cannot create session window");
        }
        S.RefreshCachedDpi();
        if (S.Callbacks.DropFile)
            DragAcceptFiles(S.Window, TRUE);
        if (Icon)
        {
            SendMessageW(S.Window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(Icon));
            SendMessageW(S.Window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(Icon));
        }
        S.Surface = CreateWindowExW(0, ScreenClass, L"远端画面（F11 切换全屏，Ctrl+Alt+Home 打开会话控制）",
            WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_TABSTOP, 0, 0, 1, 1, S.Window,
            nullptr, Instance, &S);
        if (!S.Surface)
            throw std::runtime_error("cannot create video surface");
        // Scan codes go to the host. The viewer's IME must not consume them or compose locally.
        ImmAssociateContextEx(S.Surface, nullptr, 0);
        // The sink can recreate its child HWND during streaming. Keep the whole render subtree out of input hit testing.
        S.Renderer =
            CreateWindowExW(0, RendererClass, nullptr,
                WS_CHILD | WS_VISIBLE | WS_DISABLED | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                0, 0, 1, 1, S.Surface, nullptr, Instance, nullptr);
        const auto MakePopup = [&](const wchar_t* Label)
        {
            return CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, PanelClass, Label,
                WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 1, 1, S.Window, nullptr, Instance, &S);
        };
        S.Panel = MakePopup(L"会话控制");
        S.SubPanel = MakePopup(L"二级菜单");
        S.LeafPanel = MakePopup(L"三级菜单");
        if (!S.Renderer || !S.Panel || !S.SubPanel || !S.LeafPanel)
            throw std::runtime_error("cannot create session controls");
        const auto Button = [&](const wchar_t* Label, unsigned Id, HWND Parent = nullptr)
        {
            const auto Target =
                S.Child(L"BUTTON", Label, BS_OWNERDRAW | WS_TABSTOP | WS_CLIPSIBLINGS, Id, Parent);
            SetWindowSubclass(Target, State::ControlProc, 1, reinterpret_cast<DWORD_PTR>(&S));
            return Target;
        };
        S.MenuButton = Button(L"控制中心", SessionMenuId);
        for (std::size_t Index = 0; Index < S.TabButtons.size(); ++Index)
            S.TabButtons[Index] = Button(L"", FirstTabId + static_cast<unsigned>(Index));
        S.NewDisplay = Button(L"新建并行桌面", NewDisplayId);
        S.CaptionButtons = {Button(L"最小化", CaptionMinId), Button(L"最大化", CaptionMaxId),
            Button(L"关闭远控", CaptionCloseId)};
        S.Retry = Button(L"重新连接", RetryId);
        S.Status = S.Child(L"STATIC", L"正在连接", SS_OWNERDRAW | WS_CLIPSIBLINGS, StatusId);
        S.MetricsLabel = S.Child(L"STATIC", L"", SS_OWNERDRAW | WS_CLIPSIBLINGS, MetricsId);
        SetTimer(S.Window, CaptionTimer, 1000, nullptr);
        S.Notice =
            S.Child(L"STATIC", S.LastStatus.c_str(), SS_OWNERDRAW | WS_CLIPSIBLINGS | WS_DISABLED, NoticeId);
        S.TransitionCover =
            S.Child(L"STATIC", L"正在切换画面", SS_OWNERDRAW | WS_CLIPSIBLINGS, TransitionStillId);
        const std::pair<unsigned, const wchar_t*> Actions[]{
            {PanelBackId, L"返回"},
            {DetailsId, L"连接详情"},
            {QualityId, L"画质"},
            {DisplayId, L"显示器"},
            {WindowId, L"窗口"},
            {AudioId, L"声音"},
            {SecurityId, L"安全"},
            {PeripheralsId, L"外设"},
            {ToolsId, L"更多"},
            {ClipboardId, L"剪贴板"},
            {FilesId, L"文件传输"},
            {FitId, L"按画面比例调整窗口"},
            {MaximizeId, L"最大化或还原"},
            {ViewOnlyId, L"仅观看"},
            {PrivacyBlankId, L"防窥熄屏"},
            {ScreenshotId, L"本地截屏"},
            {RecordId, L"本地录屏"},
            {TrueColorId, L"真彩 4:4:4 (无损文字)"},
            {MuteId, L"静音"},
            {VoiceMicId, L"开启麦克风语音"},
            {DetachId, L"在独立窗口打开副屏"},
            {SourceSizeId, L"跟随被控屏幕"},
            {LocalSizeId, L"匹配主控屏幕"},
            {ScreenSizesId, L"其他分辨率"},
            {TouchId, L"触控模式"},
            {TouchDirectId, L"直接触控"},
            {TouchpadId, L"触控板"},
            {ClipboardSendId, L"发送本机剪贴板文本"},
            {ClipboardReadId, L"复制远端剪贴板文本"},
            {ClipboardSyncId, L"自动同步文本"},
            {DisplayApplyId, L"切换"},
            {ReportModeId, L"诊断日志"},
            {FirstQualityId, S.Callbacks.QualityProfile ? L"高性能模式" : L"清晰"},
            {FirstQualityId + 1, S.Callbacks.QualityProfile ? L"兼容模式" : L"高码率"},
            {FirstQualityId + 2, L"流畅"},
            {FirstQualityId + 3, L"软件兼容"},
            {QualityOptionsId, L"详细画质"},
            {DisplayOptionsId, L"创建虚拟屏"},
            {FollowRateId, L"跟随主控屏刷新率"},
            {FullscreenId, L"全屏"},
            {DisconnectId, L"退出远控"},
        };
        for (const auto& [Id, Label] : Actions)
        {
            const bool IsMain = std::ranges::find(MenuActions, Id) != MenuActions.end();
            const bool IsLeaf = Id == TouchDirectId || Id == TouchpadId || Id == ClipboardSendId ||
                Id == ClipboardReadId || Id == ClipboardSyncId;
            Button(Label, Id, IsMain ? S.Panel : (IsLeaf ? S.LeafPanel : S.SubPanel));
        }
        S.Child(L"STATIC", L"帧率", SS_OWNERDRAW | SS_NOPREFIX, RateTitleId, S.SubPanel);
        S.Child(L"STATIC", L"码率", SS_OWNERDRAW | SS_NOPREFIX, BitrateTitleId, S.SubPanel);
        const auto Slider = S.Child(TRACKBAR_CLASSW, L"码率", WS_TABSTOP | TBS_NOTICKS | WS_CLIPSIBLINGS,
            BitrateSliderId, S.SubPanel);
        SendMessageW(Slider, TBM_SETPAGESIZE, 0, 5);
        S.Child(L"STATIC", L"缩放", SS_OWNERDRAW | SS_NOPREFIX, ScaleTitleId, S.SubPanel);
        for (unsigned Index = 0; Index < FrameRates.size(); ++Index)
            Button((std::to_wstring(FrameRates[Index]) + L" 帧/秒").c_str(), FirstRateId + Index, S.SubPanel);
        for (unsigned Index = 0; Index < Bitrates.size(); ++Index)
        {
            const auto Label = std::to_wstring(Bitrates[Index] / 1000) + L" Mbps";
            Button(Label.c_str(), FirstBitrateId + Index, S.SubPanel);
        }
        for (unsigned Index = 0; Index < ScreenScaleSteps.size(); ++Index)
            Button((std::to_wstring(ScreenScaleSteps[Index]) + L"%").c_str(), FirstScaleId + Index, S.SubPanel);
        S.Child(L"STATIC", L"", SS_OWNERDRAW | SS_NOPREFIX, SubmenuTitleId, S.SubPanel);
        S.Child(L"STATIC", L"", SS_OWNERDRAW | SS_NOPREFIX | SS_ENDELLIPSIS, ChoiceNoteId, S.LeafPanel);
        const auto DisplayList = S.Child(L"LISTBOX", L"远端显示器",
            WS_TABSTOP | WS_VSCROLL | LBS_NOINTEGRALHEIGHT | LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS,
            DisplayListId, S.SubPanel);
        SetWindowSubclass(DisplayList, State::ControlProc, 1, reinterpret_cast<DWORD_PTR>(&S));
        S.ModeScrollView = CreateWindowExW(0, ModeScrollClass, L"可用分辨率",
            WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 1, 1, S.LeafPanel,
            reinterpret_cast<HMENU>(static_cast<UINT_PTR>(ModeListId)), Instance, &S);
        S.Chart = S.Child(L"STATIC", L"近期发送和接收帧率趋势", SS_OWNERDRAW, ChartId, S.SubPanel);
        S.Report = S.Child(L"EDIT", L"", WS_TABSTOP | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, ReportId,
            S.SubPanel);
        for (auto Control : {S.Report, Slider})
            SetWindowSubclass(Control, State::ControlProc, 1, reinterpret_cast<DWORD_PTR>(&S));
        EnableWindow(S.Retry, static_cast<bool>(S.Callbacks.Retry));
        S.ApplyFont();
        S.ApplyTheme();
        S.Layout();
        ShowWindow(S.Window, SW_SHOW);
        if (S.Preferences.Launch == SessionLaunch::Fullscreen ||
            (S.Preferences.Launch == SessionLaunch::Remember && S.Preferences.LastFullscreen))
        {
            S.ToggleFullscreen(false);
        }
        else if (S.Callbacks.FullscreenChanged)
            S.Callbacks.FullscreenChanged(false);
        SetFocus(S.Surface);
    }

    void SessionWindow::Close()
    {
        const auto Lifetime = Implementation;
        auto& S = *Lifetime;
        S.Release();
        for (HWND* Popup : {&S.LeafPanel, &S.SubPanel, &S.Panel})
        {
            if (*Popup)
            {
                DestroyWindow(*Popup);
                *Popup = nullptr;
            }
        }
        S.ModeScrollView = nullptr;
        if (S.Window)
            DestroyWindow(S.Window);
        if (S.Font)
        {
            DeleteObject(S.Font);
            S.Font = nullptr;
        }
        if (S.CaptionFont)
        {
            DeleteObject(S.CaptionFont);
            S.CaptionFont = nullptr;
        }
        if (S.SmallFont)
        {
            DeleteObject(S.SmallFont);
            S.SmallFont = nullptr;
        }
        if (S.HeadingFont)
        {
            DeleteObject(S.HeadingFont);
            S.HeadingFont = nullptr;
        }
        if (S.IconFont)
        {
            DeleteObject(S.IconFont);
            S.IconFont = nullptr;
        }
    }

    void SessionWindow::Activate()
    {
        auto& S = *Implementation;
        if (S.Window && (SetForegroundWindow(S.Window) || GetActiveWindow() == S.Window))
            S.FocusLocal(S.CanRetry                      ? (S.Callbacks.Retry ? S.Retry : S.MenuButton)
                    : S.ExternalPanelOpen || S.PanelOpen ? S.MenuButton
                                                         : S.Surface);
    }

    void SessionWindow::Hide()
    {
        auto& S = *Implementation;
        if (S.Window)
            ShowWindow(S.Window, SW_HIDE);
    }

    void SessionWindow::SetExternalPanel(bool Open, bool RestoreFocus)
    {
        auto& State = *Implementation;
        if (std::exchange(State.ExternalPanelOpen, Open) == Open)
            return;
        if (Open)
            State.Release();
        else if (RestoreFocus && !State.Closing)
            Activate();
    }

    void SessionWindow::SetToolPane(void* Pane, bool RestoreFocus, int PreferredHeight)
    {
        auto& State = *Implementation;
        State.ToolPane = static_cast<HWND>(Pane);
        State.ToolPaneHeight = PreferredHeight;
        SetExternalPanel(Pane != nullptr, false);
        if (!State.Window)
            return;
        if (Pane)
        {
            detail::ApplyWin11PopupMaterial(State.ToolPane, State.DarkTheme && !detail::HighContrast(), false,
                State.Colors.Edge);
            State.PanelOpen = true;
            State.Layout();
        }
        else
        {
            State.DismissPanel(RestoreFocus);
        }
    }

    void SessionWindow::SetPreferences(SessionPreferences Preferences)
    {
        Implementation->Preferences = Preferences;
        Implementation->LocalKeys.reset();
    }

    void SessionWindow::SetDarkTheme(bool Dark)
    {
        auto& S = *Implementation;
        if (S.DarkTheme == Dark)
            return;
        S.DarkTheme = Dark;
        S.ApplyTheme();
    }

    void SessionWindow::Update(std::wstring_view Status, unsigned Width, unsigned Height, bool Ready,
        bool CanRetry, const SessionTools& Tools)
    {
        const auto Lifetime = Implementation;
        auto& S = *Lifetime;
        if (!S.Window)
            return;
        const bool GenerationChanged = S.ToolsGeneration != Tools.Generation;
        const bool Lost = S.Ready && !Ready;
        const bool ReadyChanged = S.Ready != (Ready && !S.Closing);
        const bool StillChanged = S.TransitionStill != Tools.TransitionStill;
        const bool RetryChanged = S.CanRetry != CanRetry && !S.Closing;
        const bool ResetInput = GenerationChanged || Lost || RetryChanged;
        const bool InputPaused = Ready && Tools.InputPaused;
        const bool ClosePanel = ResetInput && (!S.ToolPane || CanRetry);
        const bool ReturnFocus = GetFocus() == S.Retry || (S.PanelOpen && ClosePanel);
        const bool DisplaysChanged =
            S.Display != Tools.Display || !std::ranges::equal(S.Displays, Tools.Displays);
        const bool TabsChanged = DisplaysChanged || S.DisplayStreams != Tools.DisplayStreams ||
            !std::ranges::equal(S.DetachedDisplays, Tools.DetachedDisplays);
        const ScreenSize SourceSize{Tools.SourceWidth, Tools.SourceHeight};
        const bool ScreenModesChanged =
            static_cast<bool>(S.ModeOptions) != (Tools.ScreenModeOptions != nullptr) ||
            (S.ModeOptions && Tools.ScreenModeOptions &&
                (S.ModeOptions->Original != Tools.ScreenModeOptions->Original ||
                    S.ModeOptions->Sizes != Tools.ScreenModeOptions->Sizes));
        const bool ScaleChanged =
            static_cast<bool>(S.ScaleOptions) != (Tools.ScreenScaleOptions != nullptr) ||
            (S.ScaleOptions && Tools.ScreenScaleOptions && *S.ScaleOptions != *Tools.ScreenScaleOptions);
        const bool PanelChanged = ReadyChanged || TabsChanged || ScreenModesChanged || ScaleChanged ||
            S.SourceRefresh != Tools.SourceRefresh || S.SourceSize != SourceSize ||
            S.Quality != Tools.Quality || S.ConfiguredFps != Tools.ConfiguredFps ||
            S.ConfiguredKbps != Tools.ConfiguredKbps || S.MaxFps != Tools.MaxFps ||
            S.MaxBitrateMbps != Tools.MaxBitrateMbps || S.ClipboardReady != (Tools.ClipboardReady && Ready) ||
            S.ClipboardSync != (Tools.ClipboardSync && Ready) ||
            S.AudioShared != (Tools.AudioShared && Ready) || S.AudioMuted != Tools.AudioMuted ||
            S.PrivacyBlank != Tools.PrivacyBlank || S.Recording != Tools.Recording ||
            S.TrueColor != Tools.TrueColor || S.VoiceUplinkActive != Tools.VoiceUplinkActive ||
            S.FilesAvailable != (Tools.FilesAvailable && Ready) || S.VideoWidth != Width ||
            S.VideoHeight != Height || S.RelativePointer != Tools.RelativePointer;
        if (!ResetInput &&
            ((InputPaused && !S.InputPaused) ||
                ((S.Touch.Active() || S.Captured.any()) &&
                    (S.VideoWidth != Width || S.VideoHeight != Height))))
            S.Release();
        if (ResetInput)
        {
            S.CaptureCursorVisible.reset();
            ++S.SessionRevision;
            S.Release();
            if (!S.Window)
                return;
            if (ClosePanel)
                S.DismissPanel(false);
            S.Performance.Clear();
            InvalidateRect(S.Chart, nullptr, FALSE);
        }
        S.Ready = Ready && !S.Closing;
        if (!S.ConnectedSince && S.Ready)
            S.ConnectedSince = Clock::now();
        S.Quality = Tools.Quality;
        S.SourceSize = SourceSize;
        S.SourceRefresh = Tools.SourceRefresh;
        S.MaxBitrateMbps = Tools.MaxBitrateMbps;
        if (ScaleChanged)
        {
            if (Tools.ScreenScaleOptions)
                S.ScaleOptions = *Tools.ScreenScaleOptions;
            else
                S.ScaleOptions.reset();
        }
        if (ScreenModesChanged)
        {
            if (Tools.ScreenModeOptions)
                S.ModeOptions = *Tools.ScreenModeOptions;
            else
                S.ModeOptions.reset();
            if (S.PanelOpen && (S.Page == PanelPage::ScreenSizes || S.LeafPage == PanelPage::ScreenSizes))
                S.PopulateScreenModes();
        }
        S.ConfiguredFps = Tools.ConfiguredFps;
        S.ConfiguredKbps = Tools.ConfiguredKbps;
        S.MaxFps = Tools.MaxFps;
        S.DisplayStreams = Tools.DisplayStreams;
        if (TabsChanged)
            S.DetachedDisplays.assign(Tools.DetachedDisplays.begin(), Tools.DetachedDisplays.end());
        S.InputPaused = InputPaused && S.Ready;
        const bool InputCovered = S.Ready && Tools.InputCovered;
        const bool InputCoveredChanged = std::exchange(S.InputCovered, InputCovered) != InputCovered;
        S.TransitionStill = Tools.TransitionStill;
        S.RelativePointer = Tools.RelativePointer && S.Ready;
        if (S.Ready && !S.RelativePointer)
            S.Trackpad = false;
        S.ClipboardReady = Tools.ClipboardReady && S.Ready;
        S.ClipboardSync = S.Ready && Tools.ClipboardSync;
        S.AudioShared = Tools.AudioShared && S.Ready;
        S.AudioMuted = Tools.AudioMuted;
        S.PrivacyBlank = Tools.PrivacyBlank && S.Ready;
        S.Recording = Tools.Recording && S.Ready;
        S.TrueColor = Tools.TrueColor && S.Ready;
        S.VoiceUplinkActive = Tools.VoiceUplinkActive && S.Ready;
        S.Display = Tools.Display;
        if (DisplaysChanged)
            S.Displays.assign(Tools.Displays.begin(), Tools.Displays.end());
        S.ToolsGeneration = Tools.Generation;
        S.FilesAvailable = Tools.FilesAvailable && S.Ready;
        S.VideoWidth = Width;
        S.VideoHeight = Height;
        if (Status.empty())
            Status = CanRetry ? L"连接已结束" : L"正在连接…";
        const bool StatusChanged = !S.Closing && S.LastStatus != Status;
        if (StatusChanged)
            S.LastStatus = Status;
        if ((CanRetry || !S.Ready || S.InputCovered) &&
            (StatusChanged || RetryChanged || ReadyChanged || InputCoveredChanged))
            SetWindowTextW(S.Notice, S.LastStatus.c_str());
        if (RetryChanged)
            S.CanRetry = CanRetry;
        if (RetryChanged || ReadyChanged)
            S.UpdateCaptionText();
        if (TabsChanged || RetryChanged || ReadyChanged || StillChanged || InputCoveredChanged ||
            (StatusChanged && (S.CanRetry || S.InputCovered || (!S.Ready && S.Fullscreen))))
            S.Layout();
        if (S.InitialFitPending)
        {
            if (!S.InitialSourceWidth && Tools.SourceWidth && Tools.SourceHeight)
            {
                S.InitialSourceWidth = Tools.SourceWidth;
                S.InitialSourceHeight = Tools.SourceHeight;
            }
            S.FitInitialWindow();
        }
        if (ResetInput)
        {
            if (CanRetry)
                S.FocusLocal(S.Callbacks.Retry ? S.Retry : S.MenuButton);
            else if (ReturnFocus)
                S.FocusLocal(S.Surface);
        }
        if (S.PanelOpen && PanelChanged)
        {
            if (DisplaysChanged && S.Page == PanelPage::Displays)
                S.PopulateDisplays();
            const bool Relayout = DisplaysChanged || ScreenModesChanged || ScaleChanged;
            if (Relayout)
                S.LayoutPanel();
            S.UpdatePanelButtons();
            if (!Relayout)
            {
                RedrawWindow(S.Panel, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
                if (S.SubPanel && IsWindowVisible(S.SubPanel))
                    RedrawWindow(S.SubPanel, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
                if (S.LeafPanel && IsWindowVisible(S.LeafPanel))
                    RedrawWindow(S.LeafPanel, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
            }
        }
        const auto NowPerf = Clock::now();
        if (S.Ready && (NowPerf - S.LastChartUpdate >= std::chrono::milliseconds(200)) &&
            S.Performance.Record(Tools.Metrics))
        {
            S.LastChartUpdate = NowPerf;
            if (S.ReportVisible() && !S.ConnectionDetails)
                InvalidateRect(S.Chart, nullptr, FALSE);
        }
        S.LatestMetrics = Tools.Metrics;
        const auto NextTelemetry = S.FormatTelemetryText();
        if (NextTelemetry != S.CachedTelemetry)
        {
            S.CachedTelemetry = NextTelemetry;
            if (S.MetricsLabel && IsWindowVisible(S.MetricsLabel))
            {
                // UpdateWindow 立即同步重绘缓存 DIB 顶栏指标（<0.2ms），杜绝 1000Hz 鼠标移动/点击期间 WM_PAINT 饥饿！
                InvalidateRect(S.MetricsLabel, nullptr, FALSE);
                UpdateWindow(S.MetricsLabel);
            }
        }
        S.UpdateReport(ResetInput);
    }

    void* SessionWindow::VideoHandle() const
    {
        return Implementation->Surface;
    }

    void* SessionWindow::RenderHandle() const
    {
        return Implementation->Renderer;
    }

    void* SessionWindow::EnsureEmbeddedRender(unsigned TargetId)
    {
        auto& S = *Implementation;
        if (!S.Surface || !TargetId)
            return nullptr;
        if (const auto It = S.EmbeddedRenderers.find(TargetId); It != S.EmbeddedRenderers.end() && It->second)
            return It->second;
        RECT Area{};
        GetClientRect(S.Surface, &Area);
        const HWND Child = CreateWindowExW(0, RendererClass, nullptr,
            WS_CHILD | WS_DISABLED | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, std::max<int>(1, Area.right),
            std::max<int>(1, Area.bottom), S.Surface, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!Child)
            return nullptr;
        S.EmbeddedRenderers.emplace(TargetId, Child);
        return Child;
    }

    void SessionWindow::ShowEmbeddedRender(unsigned TargetId)
    {
        auto& S = *Implementation;
        if (!S.Surface || !S.Renderer)
            return;
        const bool ShowSecondary = TargetId != 0 && S.EmbeddedRenderers.contains(TargetId);
        const unsigned NextActive = ShowSecondary ? TargetId : 0;
        if (S.ActiveEmbeddedDisplay != NextActive)
            S.Release();
        S.ActiveEmbeddedDisplay = NextActive;
        RECT Area{};
        GetClientRect(S.Surface, &Area);
        const int W = std::max<int>(1, Area.right);
        const int H = std::max<int>(1, Area.bottom);
        // 零黑闪切换核心：先将目标渲染面置顶并显示（SWP_NOREDRAW 保持 D3D11 前缓冲不被擦黑），再隐藏旧渲染面！
        HWND TargetHwnd = ShowSecondary ? S.EmbeddedRenderers[TargetId] : S.Renderer;
        if (TargetHwnd)
        {
            RECT CurRc{};
            GetClientRect(TargetHwnd, &CurRc);
            UINT Flags = SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOREDRAW;
            if (CurRc.right == W && CurRc.bottom == H)
                Flags |= SWP_NOMOVE | SWP_NOSIZE;
            SetWindowPos(TargetHwnd, HWND_TOP, 0, 0, W, H, Flags);
        }
        if (ShowSecondary && IsWindowVisible(S.Renderer))
            ShowWindow(S.Renderer, SW_HIDE);
        for (const auto& [Id, Child] : S.EmbeddedRenderers)
        {
            if (!Child)
                continue;
            if ((!ShowSecondary || Id != TargetId) && IsWindowVisible(Child))
                ShowWindow(Child, SW_HIDE);
        }
        if (S.CanControl())
            S.FocusLocal(S.Surface);
        // 仅局部重绘标签按钮与状态指标，禁止整窗 RDW_ALLCHILDREN 引发闪烁与卡顿
        for (const auto Tab : S.TabButtons)
        {
            if (Tab && IsWindowVisible(Tab))
                InvalidateRect(Tab, nullptr, FALSE);
        }
        if (S.MetricsLabel && IsWindowVisible(S.MetricsLabel))
            InvalidateRect(S.MetricsLabel, nullptr, FALSE);
    }

    void SessionWindow::SetEmbeddedDisplaySize(unsigned TargetId, unsigned Width, unsigned Height)
    {
        if (!TargetId || Width < 64 || Height < 64)
            return;
        Implementation->EmbeddedSizes[TargetId] = {Width, Height};
    }

    void SessionWindow::HideEmbeddedRender(unsigned TargetId)
    {
        auto& S = *Implementation;
        const auto It = S.EmbeddedRenderers.find(TargetId);
        if (It == S.EmbeddedRenderers.end())
            return;
        if (S.ActiveEmbeddedDisplay == TargetId)
            ShowEmbeddedRender(0);
        if (It->second)
            ShowWindow(It->second, SW_HIDE);
    }

    void SessionWindow::RemoveEmbeddedRender(unsigned TargetId)
    {
        auto& S = *Implementation;
        S.EmbeddedSizes.erase(TargetId);
        const auto It = S.EmbeddedRenderers.find(TargetId);
        if (It == S.EmbeddedRenderers.end())
            return;
        if (S.ActiveEmbeddedDisplay == TargetId)
            ShowEmbeddedRender(0);
        if (It->second)
            DestroyWindow(It->second);
        S.EmbeddedRenderers.erase(It);
    }

    unsigned SessionWindow::ActiveEmbeddedDisplay() const
    {
        return Implementation->ActiveEmbeddedDisplay;
    }

} // namespace lr::windows
