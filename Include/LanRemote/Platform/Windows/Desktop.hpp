#pragma once

#include <LanRemote/Core/Input.hpp>
#include <LanRemote/Core/Quality.hpp>

#include <bitset>
#include <filesystem>
#include <functional>
#include <memory>

namespace lr::media
{
    struct VideoStill;
}

namespace lr::windows
{

    /** @brief 输入注入仅可使用当前会话授权的桌面。 */
    enum class InputDesktopScope
    {
        Default,
        AuthorizedConsoleDesktop
    };

    class InputInjector
    {
    public:
        explicit InputInjector(InputDesktopScope Scope = InputDesktopScope::Default);
        ~InputInjector();

        InputInjector(const InputInjector&) = delete;
        InputInjector& operator=(const InputInjector&) = delete;

        bool Apply(Input Event, Rect Screen, bool* IntegrityBlocked = nullptr);
        void ReleaseAll();
        [[nodiscard]] bool CoveredBySystemPrompt() const;

    private:
        bool ApplyOnWorkerThread(Input Event, Rect Screen);
        bool ApplyOnCurrentThread(Input Event, Rect Screen, bool* IntegrityBlocked);
        bool ApplyEventCore(Input Event, Rect Screen, bool IsWinlogon, bool* IntegrityBlocked);
        bool ApplyWinlogonPointerAsMouse(unsigned Phase, unsigned X12, unsigned Y12, Rect Screen,
            bool& ActiveFlag, bool HoverIsMove);
        void ReleaseAllOnCurrentThread();
        auto UpdateDesktop(bool Winlogon) -> void;
        const InputDesktopScope Scope_;
        bool Winlogon_ = false;
        std::bitset<256> Keys;
        std::bitset<6> Buttons;
        std::optional<std::array<int, 2>> Pointer;
        struct TouchContact
        {
            bool Active = false;
            int X = 0;
            int Y = 0;
        };
        std::array<TouchContact, 10> TouchContacts_{};
        bool TouchInitialized_ = false;
        bool WinlogonTouchMouse_ = false;
        void* PenDevice_ = nullptr;
        bool PenActive_ = false;
        bool WinlogonPenMouse_ = false;
        unsigned PenPressure_ = 512;
        int PenTiltX_ = 0;
        int PenTiltY_ = 0;
        int PenLastX_ = 0;
        int PenLastY_ = 0;
        struct InputWorker;
        std::unique_ptr<InputWorker> Worker_;
    };

    enum class SessionLaunch : std::uint8_t
    {
        Window,
        Fullscreen,
        Remember
    };

    struct SessionPreferences
    {
        SessionLaunch Launch = SessionLaunch::Window;
        bool LastFullscreen = false;
        bool PanelWithF8 = false;
        bool CloseWithF9 = false;
        bool ExitWithF10 = false;
    };

    struct SessionCallbacks
    {
        std::function<void(lr::Input)> Input;
        std::function<void(lr::Input, unsigned)> InputForDisplay;
        std::function<void()> Closed;
        std::function<void(VideoConfig)> Quality;
        std::function<std::wstring()> Details;
        std::function<void(bool)> Clipboard;
        std::function<void()> Retry;
        std::function<void(bool)> MuteAudio;
        std::function<void(unsigned)> SelectDisplay;
        std::function<void()> Files;
        std::function<void(bool)> ClipboardSync;
        /** @brief 复制后通知同步，粘贴时传入回调，在文本同步完成后恢复按键。 */
        std::function<void(std::function<void(bool)>)> ClipboardShortcut;
        std::function<void()> OpenDisplays;
        std::function<void()> CreateExtendedDisplay;
        /** @brief 移除指定扩展虚拟屏（0 表示移除最近创建的扩展虚拟屏）。 */
        std::function<void(unsigned)> RemoveExtendedDisplay;
        std::function<void(bool)> FullscreenChanged;
        std::function<void(QualityPolicy)> QualityProfile;
        std::function<void(unsigned)> DetachDisplay;
        std::function<void(std::optional<unsigned>, std::optional<unsigned>)> QuickQuality;
        std::function<void(ScreenSize)> ScreenResolution;
        std::function<void(unsigned)> ScreenScale;
        std::function<bool()> SendSas;
        std::function<void(bool)> PrivacyBlank;
        std::function<void(std::filesystem::path)> DropFile;
        std::function<void()> Screenshot;
        std::function<void()> ToggleRecording;
        std::function<void(bool)> TrueColor;
        std::function<void(bool)> ToggleVoiceMic;
        /** @brief 实时切换普通模式 / 帧率实时打满 / 码率实时打满（零断连热生效）。 */
        std::function<void(bool, bool)> StreamPerformance;
        /** @brief 请求立即重绘指定显示器（0 表示主屏）的最近一帧以消除缩放黑边。 */
        std::function<void(unsigned)> ExposeVideo;
    };

    struct SessionMetrics
    {
        // A negative rate or RTT means the source has not reported a measurement.
        double SendFps = -1;
        double ReceiveFps = -1;
        double RtpMbps = -1;
        double MediaRttMs = -1;
        std::uint64_t Dropped = 0;
        std::uint64_t Frames = 0;
        double SignalingRttMs = -1;
        double InputRttMs = -1;
        bool FastInputActive = false;
        std::wstring Codec;
        bool operator==(const SessionMetrics&) const = default;
    };

    struct SessionTools
    {
        bool ClipboardReady = false;
        bool AudioShared = false;
        bool AudioMuted = false;
        unsigned Display = 0;
        std::span<const DisplayMode> Displays{};
        std::uint64_t Generation = 0;
        bool FilesAvailable = false;
        SessionMetrics Metrics{};
        bool ClipboardSync = false;
        bool RelativePointer = false;
        unsigned SourceWidth = 0, SourceHeight = 0;
        std::shared_ptr<const media::VideoStill> TransitionStill;
        bool InputCovered = false;
        bool InputPaused = false;
        QualityMode Quality = QualityMode::Custom;
        bool DisplayStreams = false;
        std::span<const unsigned> DetachedDisplays{};
        unsigned ConfiguredFps = 60, ConfiguredKbps = 0, MaxFps = 60;
        const ScreenModes* ScreenModeOptions = nullptr;
        const ScreenScales* ScreenScaleOptions = nullptr;
        unsigned SourceRefresh = 0;
        unsigned MaxBitrateMbps = 50;
        bool PrivacyBlank = false;
        bool Recording = false;
        bool TrueColor = false;
        bool VoiceUplinkActive = false;
        bool FullFps = false;
        bool FullBitrate = false;
    };

    class SessionWindow
    {
    public:
        explicit SessionWindow(SessionCallbacks Callbacks);
        ~SessionWindow();
        SessionWindow(const SessionWindow&) = delete;
        SessionWindow& operator=(const SessionWindow&) = delete;
        void Create(std::wstring_view Title, void* Icon = nullptr, bool DedicatedThread = false);
        void Close();
        void Hide();
        void Activate();
        void SetExternalPanel(bool Open, bool RestoreFocus);
        void SetToolPane(void* Pane, bool RestoreFocus, int PreferredHeight = 492);
        void SetPreferences(SessionPreferences Preferences);
        void SetDarkTheme(bool Dark);
        /** @brief 线程安全地更新远端操作系统硬件光标形状（低延迟同步至本地 HCURSOR）。 */
        void SetRemoteCursor(CursorShapeId Shape);
        void Update(std::wstring_view Status, unsigned Width, unsigned Height, bool Ready,
            bool CanRetry = false, const SessionTools& Tools = {});
        [[nodiscard]] void* VideoHandle() const;
        [[nodiscard]] void* RenderHandle() const;
        /** @brief 为并行桌面/副屏预创建内嵌子渲染面 HWND（与主渲染面同级），实现 0.1ms 无感秒切标签。 */
        [[nodiscard]] void* EnsureEmbeddedRender(unsigned DisplayId);
        /** @brief 立即将指定并行桌面（0 表示主屏）切换为当前可见渲染面并同步输入目标，耗时 <0.1ms。 */
        void ShowEmbeddedRender(unsigned DisplayId);
        /** @brief 更新指定并行桌面当前流的画面分辨率，确保内嵌模式下的坐标映射与窗口比例准确。 */
        void SetEmbeddedDisplaySize(unsigned DisplayId, unsigned Width, unsigned Height);
        /** @brief 立即隐藏指定并行桌面的内嵌渲染面（延迟销毁 HWND 直到后台流完全停止）。 */
        void HideEmbeddedRender(unsigned DisplayId);
        /** @brief 销毁指定并行桌面的内嵌渲染面（流完全关闭后调用）。 */
        void RemoveEmbeddedRender(unsigned DisplayId);
        /** @brief 返回当前内嵌可见的并行桌面 Id（0 表示显示主渲染面）。 */
        [[nodiscard]] unsigned ActiveEmbeddedDisplay() const;

    private:
        struct State;
        std::shared_ptr<State> Implementation;
    };

} // namespace lr::windows
