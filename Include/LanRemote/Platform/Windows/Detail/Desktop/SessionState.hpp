#pragma once

/** @file
 * @brief Windows 远控会话窗口内部 PIMPL 状态定义与跨编译单元方法声明。
 */

#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Platform/Windows/Detail/Desktop/SessionIds.hpp>
#include <LanRemote/Platform/Windows/Detail/SessionPerformancePanel.hpp>
#include <LanRemote/Platform/Windows/Detail/SessionStyle.hpp>

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>

#include <array>
#include <atomic>
#include <bitset>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace lr::windows
{
    /**
     * @brief SessionWindow 的内部 Win32 状态与交互实现。
     * @details 所有方法在会话窗口所属 UI 线程调用，跨多个单职责编译单元分担实现。
     */
    struct SessionWindow::State : std::enable_shared_from_this<State>
    {
        explicit State(SessionCallbacks CallbacksValue)
            : Callbacks(std::move(CallbacksValue))
        {
        }

        // ---- 回调与窗口句柄 ----
        SessionCallbacks Callbacks;
        HWND Window = nullptr;
        std::atomic<HWND> WindowHandle{nullptr};
        HWND Surface = nullptr;
        std::atomic<HWND> SurfaceHandle{nullptr};
        HWND Status = nullptr;
        HWND MetricsLabel = nullptr;
        HWND Panel = nullptr;
        HWND SubPanel = nullptr;
        HWND LeafPanel = nullptr;
        HWND ModeScrollView = nullptr;
        HWND MenuButton = nullptr;
        HWND Renderer = nullptr;
        std::atomic<HWND> RendererHandle{nullptr};
        HWND ToolPane = nullptr;
        bool ToolRequested = false;
        std::map<unsigned, HWND> EmbeddedRenderers;
        std::map<unsigned, std::pair<unsigned, unsigned>> EmbeddedSizes;
        unsigned ActiveEmbeddedDisplay = 0;
        std::atomic<unsigned> ActiveEmbeddedDisplayAtomic{0};
        int LastCaptionWidth = 0;

        // ---- 独立 Win32 UI 线程与跨线程合并投递状态（SessionThread.cpp） ----
        struct PendingUpdatePayload
        {
            std::wstring Status;
            unsigned Width = 0;
            unsigned Height = 0;
            bool Ready = false;
            bool CanRetry = false;
            SessionTools Tools{};
            std::vector<DisplayMode> DisplaysCopy;
            std::vector<unsigned> DetachedCopy;
            std::optional<ScreenModes> ModesCopy;
            std::optional<ScreenScales> ScalesCopy;
        };

        bool DedicatedThread = false;
        std::atomic<DWORD> UiThreadId{0};
        std::thread UiThread;
        std::mutex UiTaskMutex;
        std::deque<std::function<void()>> UiTasks;
        std::mutex PendingUpdateMutex;
        std::optional<PendingUpdatePayload> PendingUpdate;
        bool UpdatePosted = false;
        int ToolPaneHeight = 492;
        std::array<HWND, detail::CaptionHits.size()> CaptionButtons{};
        std::array<HWND, MaxSessionDisplays> TabButtons{};
        HWND NewDisplay = nullptr;
        RECT TabBounds{};
        unsigned DragDisplay = 0;
        POINT DragStart{};
        HWND Retry = nullptr;
        HWND Notice = nullptr;
        HWND Report = nullptr;
        HWND Chart = nullptr;
        HWND TransitionCover = nullptr;

        // ---- 字体、主题与实时指标 ----
        HFONT Font = nullptr;
        HFONT CaptionFont = nullptr;
        HFONT SmallFont = nullptr;
        HFONT HeadingFont = nullptr;
        HFONT MetricFont = nullptr;
        HFONT IconFont = nullptr;
        HWND HoveredButton = nullptr;
        LRESULT CaptionHover = HTNOWHERE;
        LRESULT CaptionPress = HTNOWHERE;
        bool DarkTheme = false;
        bool MicaActive = false;
        detail::SessionPalette Colors = detail::SelectSessionPalette(false, false);
        SessionMetrics LatestMetrics{};
        std::wstring CachedTelemetry;
        std::vector<ScreenSize> SortedModes;

        // ---- 输入捕获、触控与快捷键状态 ----
        std::optional<Input> PendingMove;
        Clock::time_point LastMoveEmit{};
        Clock::time_point LastChartUpdate{};
        TouchGesture Touch;
        bool Trackpad = false;
        bool RelativePointer = false;
        bool GameMouseLocked = false;
        bool RawMouseRegistered = false;
        bool LastInputTouch = false;
        std::optional<bool> CaptureCursorVisible;
        UINT_PTR InputEpoch = 1;
        bool MovePosted = false;
        bool InputTouched = false;
        std::bitset<6> Captured;
        std::bitset<256> PressedKeys;
        // 从粘贴键到同步完成期间的短队列，失焦或会话变化时与修饰键一起释放。
        std::vector<Input> PasteKeys;
        std::bitset<256> SwallowedHookKeys;
        CursorShapeId RemoteCursor = CursorShapeId::Arrow;

        // ---- 布局与 1/2/3 级菜单状态 ----
        WINDOWPLACEMENT Placement{};
        RECT StageBounds{};
        RECT MainMenuBounds{};
        RECT SubmenuBounds{};
        RECT LeafBounds{};
        bool SubOpensLeft = false;
        bool LeafOpensLeft = false;
        std::optional<POINT> SubmenuOrigin;
        std::optional<POINT> LastMenuPointer;
        std::optional<POINT> LeafOrigin;
        std::optional<POINT> LastSubPointer;
        unsigned DeferredMenuAction = 0;
        unsigned DeferredLeafAction = 0;
        int ModeScrollY = 0;
        int ModeHoverIdx = -1;
        bool ModeScrollbarHover = false;
        bool ModeThumbDragging = false;
        int ModeThumbDragStartY = 0;
        int ModeThumbDragStartScroll = 0;
        detail::PanelPage LeafPage = detail::PanelPage::Menu;

        // ---- 会话运行状态与远端配置 ----
        unsigned VideoWidth = 0;
        unsigned VideoHeight = 0;
        std::shared_ptr<const media::VideoStill> TransitionStill;
        bool Ready = false;
        bool Fullscreen = false;
        bool Closing = false;
        bool InputCovered = false;
        bool InputPaused = false;
        bool ViewOnly = false;
        bool DockVisible = false;
        bool PanelOpen = false;
        bool ConnectionDetails = false;
        bool LocalDialog = false;
        bool ExternalPanelOpen = false;
        bool IntegratedFrame = false;
        bool MovingWindow = false;
        bool InitialFitPending = true;
        unsigned InitialSourceWidth = 0;
        unsigned InitialSourceHeight = 0;
        SessionPreferences Preferences;
        std::bitset<256> LocalKeys;
        detail::PanelPage Page = detail::PanelPage::Menu;
        bool CanRetry = false;
        bool ClipboardReady = false;
        bool ClipboardSync = false;
        bool AudioShared = false;
        bool AudioMuted = false;
        bool PrivacyBlank = false;
        bool Recording = false;
        bool TrueColor = false;
        bool VoiceUplinkActive = false;
        bool FullFps = false;
        bool FullBitrate = false;
        unsigned Display = 0;
        std::vector<DisplayMode> Displays;
        std::vector<unsigned> DetachedDisplays;
        QualityMode Quality = QualityMode::Custom;
        unsigned ConfiguredFps = 60;
        unsigned ConfiguredKbps = 0;
        unsigned MaxFps = 60;
        unsigned SourceRefresh = 0;
        unsigned MaxBitrateMbps = 50;
        bool AdjustingBitrate = false;
        int BitrateDragX = -1;
        int BitrateGrabOffset = 0;
        bool DisplayStreams = false;
        ScreenSize SourceSize{};
        std::optional<ScreenModes> ModeOptions;
        std::optional<ScreenScales> ScaleOptions;
        [[nodiscard]] auto ScaleCount() const -> unsigned;
        [[nodiscard]] auto ScaleValue(unsigned Id) const -> unsigned;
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

        // ---- 顶栏、布局、DPI 与外观（SessionChrome.cpp） ----
        auto RefreshCachedDpi()
            -> void;
        [[nodiscard]] auto Scaled(int Dip) const
            -> int;
        [[nodiscard]] auto CaptionButtonsWidth() const
            -> int;
        auto ApplyCaptionFrame() const
            -> void;
        [[nodiscard]] auto CaptionButton(LRESULT Hit) const
            -> HWND;
        auto SetCaptionHover(LRESULT Hit)
            -> void;
        auto RunCaptionButton(LRESULT Hit)
            -> void;
        [[nodiscard]] auto CaptionHit(POINT Point) const
            -> LRESULT;
        auto UpdateCaptionText() const
            -> void;
        [[nodiscard]] auto LocalScreenSize() const
            -> ScreenSize;
        [[nodiscard]] static auto SizeLabel(ScreenSize Size)
            -> std::wstring;
        [[nodiscard]] auto DisplayName(const DisplayMode& Mode) const
            -> std::wstring;
        [[nodiscard]] auto IsCurrentDisplay(const DisplayMode& Mode) const
            -> bool;
        [[nodiscard]] auto ActiveVideoSize() const
            -> std::pair<unsigned, unsigned>;
        auto FitInitialWindow()
            -> void;
        auto Child(const wchar_t* Cls, const wchar_t* Label, DWORD Style, unsigned Id,
            HWND Parent = nullptr) const
            -> HWND;
        [[nodiscard]] auto Control(unsigned Id) const
            -> HWND;
        [[nodiscard]] auto IsMenuPopup(HWND Target) const noexcept
            -> bool;
        [[nodiscard]] auto IsToolPopup(HWND Target) const noexcept
            -> bool;
        [[nodiscard]] auto ReportVisible() const
            -> bool;
        [[nodiscard]] auto WrappedHeight(std::wstring_view Text, int Width, int MaxLines) const
            -> int;
        auto LayoutCaption(int Width)
            -> bool;
        auto SyncHiddenEmbeddedRendererSizes()
            -> void;
        auto Layout()
            -> void;
        /// 仅桌面宿主内嵌图标字体，独立测试与其他宿主沿用系统字形。
        [[nodiscard]] static auto HasBundledIcons()
            -> bool;
        auto ApplyFont()
            -> void;
        auto ApplyTheme()
            -> void;
        auto RevealAtTop(WPARAM MouseKeys, LPARAM Point)
            -> bool;
        auto ExpireDock()
            -> void;
        auto ToggleFullscreen(bool FromShortcut = true)
            -> void;
        [[nodiscard]] auto HandleTabMouseMessage(HWND Target, unsigned Tab, UINT Message, LPARAM LParam)
            -> std::optional<LRESULT>;

        // ---- 1/2/3 级控制中心弹出菜单（SessionMenus.cpp / SessionLayout.cpp） ----
        auto PlaceInPopup(std::bitset<256>& Visible, HWND Container, unsigned Id, int Left, int Y, int W,
            int H) const
            -> void;
        auto CreatePanelControls(HINSTANCE Instance)
            -> void;
        auto LayoutSubmenuContent(std::bitset<256>& Visible, const detail::MenuLayoutMetrics& Metrics,
            int SubWidth, int SubHeight, bool CanDetach) const
            -> void;
        auto LayoutLeafPopup(std::bitset<256>& Visible, const detail::MenuLayoutMetrics& Metrics)
            -> void;
        auto LayoutPanel()
            -> void;
        auto CloseToolPane()
            -> void;
        auto DismissPanel(bool RestoreFocus = true)
            -> void;
        auto ShowLeafPanel(detail::PanelPage Next)
            -> void;
        auto ShowPanel(detail::PanelPage Next, bool TakeFocus = true)
            -> void;
        auto StopSubmenuHover()
            -> void;
        auto StopLeafHover()
            -> void;
        auto HoverMenuRow(unsigned Id, POINT ScreenPointer)
            -> void;
        auto HoverSubmenuRow(unsigned Id, POINT ScreenPointer)
            -> void;
        auto CommitSubmenuHover()
            -> void;
        auto CommitLeafHover()
            -> void;

        // ---- 自绘界面、遥测栏与分辨率滚动列表（SessionPaint.cpp） ----
        [[nodiscard]] auto FormatTelemetryText() const
            -> std::wstring;
        auto DrawCaptionStatus(const DRAWITEMSTRUCT& Item) const
            -> void;
        auto DrawCaptionMetrics(const DRAWITEMSTRUCT& Item) const
            -> void;
        auto DrawNotice(const DRAWITEMSTRUCT& Item) const
            -> void;
        auto DrawTransitionStill(const DRAWITEMSTRUCT& Item) const
            -> void;
        auto DrawDisplay(const DRAWITEMSTRUCT& Item) const
            -> void;
        [[nodiscard]] auto PopupGlassActive() const noexcept
            -> bool;
        [[nodiscard]] auto ModeRowHeight() const noexcept
            -> int;
        [[nodiscard]] auto ModeMaxScroll() const noexcept
            -> int;
        auto ClampModeScroll() noexcept
            -> void;
        [[nodiscard]] auto ModeThumbRect(int W, int H) const noexcept
            -> RECT;
        auto PaintModeScroll(HDC TargetDc, int W, int H) const
            -> void;
        auto DrawPopupLabel(const DRAWITEMSTRUCT& Item) const
            -> void;
        auto DrawScreenMode(const DRAWITEMSTRUCT& Item) const
            -> void;
        [[nodiscard]] auto BitrateRail(HWND Slider) const -> RECT;
        auto DrawBitrateSlider(HWND Slider, HDC Dc) const -> void;
        auto TrackBitrate(HWND Slider, int PointerX, bool Commit) -> void;
        auto CancelBitrateDrag() -> void;
        auto PaintPanelBackground(HWND Hwnd, HDC Dc) const
            -> void;
        auto PaintWindowBackground(HWND Hwnd, HDC Dc) const
            -> void;
        [[nodiscard]] auto HandleCtlColor(UINT Message, HDC Dc, HWND Target) const
            -> LRESULT;
        [[nodiscard]] auto HandleDrawItem(HWND Hwnd, WPARAM WParam, LPARAM LParam) const
            -> bool;

        // ---- 自绘按钮与状态标签（SessionButtons.cpp） ----
        struct ButtonDrawFlags
        {
            unsigned Id = 0;
            bool Focused = false;
            bool Enabled = false;
            bool FrameButton = false;
            bool Hot = false;
            bool Exit = false;
            bool Danger = false;
            bool Primary = false;
            bool Dock = false;
            bool IsTab = false;
            std::size_t TabIndex = MaxSessionDisplays;
            bool ActiveTab = false;
            bool DetachedTab = false;
            bool RateCell = false;
            bool BitrateCell = false;
            bool ScaleCell = false;
            bool InPopup = false;
            bool Selected = false;
            bool IconOnly = false;
            bool Accent = false;
            bool CommandRow = false;
        };

        [[nodiscard]] auto ButtonGlyph(unsigned Id) const
            -> wchar_t;
        [[nodiscard]] auto ButtonDetail(unsigned Id) const
            -> std::wstring;
        auto DrawPopupButton(const DRAWITEMSTRUCT& Item, const ButtonDrawFlags& Flags) const
            -> void;
        auto DrawCaptionBarButton(const DRAWITEMSTRUCT& Item, const ButtonDrawFlags& Flags) const
            -> void;
        auto DrawStandardButton(const DRAWITEMSTRUCT& Item, const ButtonDrawFlags& Flags) const
            -> void;
        [[nodiscard]] auto DrawButton(const DRAWITEMSTRUCT& Item) const
            -> bool;

        // ---- 输入捕获、鼠标锁定、焦点与拖放（SessionInput.cpp） ----
        [[nodiscard]] auto SessionActive() const
            -> bool;
        [[nodiscard]] auto CanControl() const
            -> bool;
        [[nodiscard]] auto VideoInputAllowed() const
            -> bool;
        [[nodiscard]] auto SurfaceFocused() const
            -> bool;
        auto Emit(Input Event)
            -> void;
        auto SetPointerMode(bool TouchInput)
            -> void;
        [[nodiscard]] auto ResolveRemoteCursor() const
            -> HCURSOR;
        auto ApplyRemoteCursor(CursorShapeId Shape)
            -> void;
        auto SetGameMouseLock(bool Locked)
            -> void;
        auto Release(bool NotifyPeer = true)
            -> void;
        auto FlushMove()
            -> void;
        auto ScheduleMove()
            -> void;
        auto OnMoveMessage(UINT_PTR Epoch)
            -> void;
        auto SendOrdered(Input Event)
            -> void;
        auto FocusLocal(HWND Target) const
            -> void;
        auto FocusVideoOrRetry() const
            -> void;
        [[nodiscard]] auto Focusables() const
            -> std::vector<HWND>;
        auto HandleDropFiles(HDROP Drop)
            -> void;
        static auto DisableSurfaceIme(HWND Target)
            -> void;

        // ---- 输入消息转换、触控与快捷键（InputEvents.cpp） ----
        [[nodiscard]] static auto TouchMouseMessage()
            -> bool;
        [[nodiscard]] auto IgnoreMouseMessage()
            -> bool;
        [[nodiscard]] auto Position(int X, int Y, bool ClampToVideo = false) const
            -> std::optional<Input>;
        auto HandleRawMouseInput(LPARAM LParam)
            -> void;
        auto HandleWheel(UINT Message, WPARAM WParam, LPARAM LParam)
            -> bool;
        auto HandleTouch(UINT Message, WPARAM Param)
            -> bool;
        auto Shortcut(UINT Message, WPARAM Key, LPARAM Flags)
            -> bool;
        auto HandleScreenMouseMove(WPARAM WParam, LPARAM LParam)
            -> void;
        auto HandleScreenMouseButton(HWND Hwnd, UINT Message, WPARAM WParam, LPARAM LParam)
            -> LRESULT;
        auto HandleScreenKey(UINT Message, WPARAM WParam, LPARAM LParam)
            -> void;
        auto HandleControlKeyDown(HWND Target, WPARAM WParam)
            -> bool;
        auto InstallKeyboardHook()
            -> void;
        auto RemoveKeyboardHook()
            -> void;
        static LRESULT CALLBACK LowLevelKeyboardProc(int Code, WPARAM WParam, LPARAM LParam);

        // ---- 控件命令、列表数据与诊断报告（SessionCommands.cpp） ----
        auto ChooseDisplay(unsigned Id)
            -> void;
        auto StepDisplay(int Delta)
            -> void;
        auto PopulateDisplays() const
            -> void;
        auto PopulateScreenModes()
            -> void;
        auto ChooseScreenMode(int Index = -1)
            -> void;
        [[nodiscard]] auto ConfiguredBitrateMbps() const
            -> unsigned;
        auto SetBitrateLabel(unsigned Mbps) const
            -> void;
        auto AdjustBitrate(unsigned Action)
            -> void;
        auto UpdatePanelButtons() const
            -> void;
        auto UpdateReport(bool NewPage = false)
            -> void;
        auto ScrollReport(int Delta)
            -> void;
        auto OpenDialog(const std::function<void()>& Callback)
            -> void;
        auto OpenSessionOptions(unsigned Id, std::uint64_t Revision)
            -> void;
        auto RequestClose()
            -> void;
        auto HandleDetachDisplayCommand()
            -> void;
        auto HandleIndexedPanelCommand(unsigned Id)
            -> void;
        auto Command(unsigned Id)
            -> void;

        // ---- 窗口类注册、独立 UI 线程与控件构造辅助（SessionWindow.cpp / SessionThread.cpp） ----
        static auto RegisterWindowClasses(HINSTANCE Instance)
            -> void;
        [[nodiscard]] auto CreateSubclassedButton(const wchar_t* Label, unsigned Id,
            HWND Parent = nullptr)
            -> HWND;
        [[nodiscard]] auto OnUiThread() const noexcept
            -> bool;
        auto PostUiTask(std::function<void()> Task)
            -> bool;
        auto InvokeSyncOnUiThread(std::function<void()> Task)
            -> void;
        auto DrainUiTasks()
            -> void;
        auto EnqueueCoalescedUpdate(std::wstring_view Status, unsigned Width, unsigned Height, bool Ready,
            bool CanRetry, const SessionTools& Tools)
            -> void;
        auto DrainPendingUpdate()
            -> void;
        auto ApplyUpdate(std::wstring_view Status, unsigned Width, unsigned Height, bool Ready,
            bool CanRetry, const SessionTools& Tools)
            -> void;
        auto CreateOnCurrentThread(std::wstring_view Title, void* Icon)
            -> void;
        auto DestroyOnCurrentThread()
            -> void;
        auto RequestVideoExpose() const
            -> void;
        [[nodiscard]] auto EnsureEmbeddedRenderOnUi(unsigned TargetId)
            -> void*;
        auto ShowEmbeddedRenderOnUi(unsigned TargetId)
            -> void;
        auto HideEmbeddedRenderOnUi(unsigned TargetId)
            -> void;
        auto RemoveEmbeddedRenderOnUi(unsigned TargetId)
            -> void;

        // ---- Win32 窗口过程与子类化过程（SessionProcs.cpp） ----
        static LRESULT CALLBACK ControlProc(HWND Target, UINT Message, WPARAM WParam, LPARAM LParam,
            UINT_PTR SubclassId, DWORD_PTR Ref);
        static LRESULT CALLBACK RendererProc(HWND Hwnd, UINT Message, WPARAM WParam, LPARAM LParam);
        static LRESULT CALLBACK ScreenProc(HWND Hwnd, UINT Message, WPARAM WParam, LPARAM LParam);
        static LRESULT CALLBACK ModeScrollProc(HWND Hwnd, UINT Message, WPARAM WParam, LPARAM LParam);
        static LRESULT CALLBACK PanelProc(HWND Hwnd, UINT Message, WPARAM WParam, LPARAM LParam);
        static LRESULT CALLBACK WindowProc(HWND Hwnd, UINT Message, WPARAM WParam, LPARAM LParam);
    };
} // namespace lr::windows
