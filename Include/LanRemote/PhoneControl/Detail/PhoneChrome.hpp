#pragma once

/** @file
 * @brief 手机会话标题栏、导航和控制中心，仅在窗口线程使用。
 */

#include <LanRemote/Platform/Windows/Detail/SessionStyle.hpp>

#include <windows.h>

#include "PhoneMirror.hpp"
#include "PhoneWire.hpp"

namespace lr::phone::detail
{
    /** @brief 窗口命令。原生测试用相同的菜单项 ID 找到目标。 */
    enum class PhoneAction
    {
        None,
        Control,
        Minimize,
        Maximize,
        Close,
        Back,
        Home,
        Recents,
        Down,
        Up,
        Paste,
        Normal,
        Dim,
        Off,
        Quality,
        Auto,
        Native,
        High,
        Landscape,
        Wide,
        Portrait,
        Rate,
        Fps60,
        Fps90,
        Fps120,
        Fps144,
        Audio,
        Virtual,
        Apps,
        Refresh,
        Stats
    };

    /** @brief 借用所属窗口和实时状态，所有弹窗都随会话销毁。 */
    class PhoneChrome
    {
    public:
        static constexpr int Top = 34;
        static constexpr int Dock = 40;

        PhoneChrome(const PhoneTelemetry& State, const std::wstring& Name, bool Dark);
        ~PhoneChrome();
        PhoneChrome(const PhoneChrome&) = delete;
        auto operator=(const PhoneChrome&) -> PhoneChrome& = delete;
        auto Configure(HWND Owner, UINT Dpi) -> void;
        auto Layout(int Width, int Height) -> void;
        auto Paint(HDC Dc) const -> void;
        auto Hit(int X, int Y) const -> PhoneAction;
        auto FrameHit(POINT Point) const -> LRESULT;
        auto ToggleMenu(MirrorQuality Quality, int Preset) -> void;
        auto Hide() -> void;
        auto Update() -> void;

        [[nodiscard]] auto Visible() const -> bool
        {
            return IsWindowVisible(Main_.Window) != FALSE;
        }

        auto MenuKey(WPARAM Key) -> bool;
        auto MenuCommand(PhoneAction Id) -> bool;
        auto Anchor() const -> POINT;
        std::function<void(PhoneAction)> Invoke;
        PhoneAction Hover = PhoneAction::None;
        PhoneAction Press = PhoneAction::None;

    private:
        using Canvas = lr::windows::detail::GlassSurface;

        struct Button
        {
            PhoneAction Id;
            RECT Box;
        };

        struct Row
        {
            PhoneAction Id;
            std::wstring Label;
            std::wstring Value;
            wchar_t Icon = 0;
            bool Checked = false;
            bool Group = false;
        };

        struct Panel
        {
            PhoneChrome* Chrome;
            HWND Window = nullptr;
            std::vector<Row> Rows;
            int Hot = -1;
            int Pressed = -1;
        };

        static LRESULT CALLBACK PopupProc(HWND Window, UINT Msg, WPARAM W, LPARAM L);
        auto Px(int Dip) const -> int;
        auto DrawTop(Canvas& Bar) const -> void;
        auto DrawDock(Canvas& Bar) const -> void;
        auto DrawPanel(const Panel& Menu, HDC Dc) const -> void;
        auto Rows(PhoneAction Parent) const -> std::vector<Row>;
        auto Show(Panel& Menu, POINT At) -> void;
        auto Select(Panel& Menu, int Index) -> void;
        auto Run(Panel& Menu, int Index) -> void;
        auto Bounds(const Panel& Menu, int Index) const -> RECT;
        auto IndexAt(const Panel& Menu, POINT Point) const -> int;
        auto Icon(Canvas& Bar, RECT Box, wchar_t Glyph, COLORREF Ink) const -> void;

        const PhoneTelemetry& State_;
        const std::wstring& Name_;
        bool Dark_;
        HWND Owner_ = nullptr;
        UINT Dpi_ = 96;
        int Width_ = 0;
        int Height_ = 0;
        bool Glass_ = false;
        lr::windows::detail::SessionPalette Colors_{};
        HFONT Text_ = nullptr;
        HFONT Small_ = nullptr;
        HFONT Icons_ = nullptr;
        HFONT Symbols_ = nullptr;
        HWND Tips_ = nullptr;
        std::vector<Button> Buttons_;
        Panel Main_{this};
        Panel Sub_{this};
        PhoneAction Parent_ = PhoneAction::None;
        MirrorQuality Quality_ = MirrorQuality::Automatic;
        int Preset_ = 0;
        bool InSub_ = false;
    };
} // namespace lr::phone::detail
