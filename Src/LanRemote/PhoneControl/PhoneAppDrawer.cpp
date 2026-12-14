#include "PhoneWire.hpp"

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <uxtheme.h>

#include <algorithm>
#include <cwctype>
#include <string>
#include <utility>
#include <vector>

namespace lr::phone::detail
{
    namespace
    {
        constexpr wchar_t DrawerClassName[] = L"LanRemote.PhoneAppDrawer";
        constexpr UINT IdSearchEdit = 2001;
        constexpr UINT IdAppList = 2002;
        constexpr DWORD DwmAttrDarkMode = 20;
        constexpr DWORD DwmAttrCornerPref = 33;

        auto Utf8ToWide(std::string_view Text)
            -> std::wstring
        {
            if (Text.empty()) return {};
            const int Needed = MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), nullptr, 0);
            if (Needed <= 0) return {};
            std::wstring Out(static_cast<std::size_t>(Needed), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), Out.data(), Needed);
            return Out;
        }

        auto LowerWide(std::wstring S)
            -> std::wstring
        {
            for (wchar_t& Ch : S)
            {
                Ch = static_cast<wchar_t>(std::towlower(Ch));
            }
            return S;
        }

        struct DrawerRow
        {
            std::wstring Label;
            std::wstring Sub;
            std::string Component;
            bool Pinned = false;
        };
    } // namespace

    /** @brief 原生 Win32 Fluent 风格手机虚拟屏应用启动器弹窗（支持即时搜索过滤、键盘回车启动、单点击拉起）。 */
    class PhoneAppDrawer
    {
    public:
        PhoneAppDrawer(HWND Owner, bool DarkTheme, std::function<void(std::string)> OnSelect)
            : Owner_(Owner)
            , DarkTheme_(DarkTheme)
            , OnSelect_(std::move(OnSelect))
        {
            RegisterClassOnce();
            BgColor_ = DarkTheme_ ? RGB(24, 29, 39) : RGB(248, 250, 252);
            SurfaceColor_ = DarkTheme_ ? RGB(33, 40, 54) : RGB(255, 255, 255);
            BorderColor_ = DarkTheme_ ? RGB(58, 69, 90) : RGB(203, 213, 225);
            TextPrimary_ = DarkTheme_ ? RGB(241, 245, 249) : RGB(15, 23, 42);
            TextSub_ = DarkTheme_ ? RGB(148, 163, 184) : RGB(100, 116, 139);
            HoverColor_ = DarkTheme_ ? RGB(49, 62, 86) : RGB(236, 243, 255);
            AccentColor_ = DarkTheme_ ? RGB(96, 165, 250) : RGB(37, 99, 235);

            BgBrush_ = CreateSolidBrush(BgColor_);
            SurfaceBrush_ = CreateSolidBrush(SurfaceColor_);

            Hwnd_ = CreateWindowExW(
                WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                DrawerClassName, L"启动手机应用",
                WS_POPUP | WS_BORDER | WS_CLIPCHILDREN,
                0, 0, 320, 420,
                Owner_, nullptr, GetModuleHandleW(nullptr), this);
            if (!Hwnd_) return;

            const BOOL Dark = DarkTheme_ ? TRUE : FALSE;
            (void)DwmSetWindowAttribute(Hwnd_, DwmAttrDarkMode, &Dark, sizeof(Dark));
            const DWORD CornerRound = 2; // DWMWCP_ROUND
            (void)DwmSetWindowAttribute(Hwnd_, DwmAttrCornerPref, &CornerRound, sizeof(CornerRound));

            SearchEdit_ = CreateWindowExW(
                0, L"EDIT", L"",
                WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP,
                12, 12, 296, 30,
                Hwnd_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IdSearchEdit)),
                GetModuleHandleW(nullptr), nullptr);
            SendMessageW(SearchEdit_, 0x1501 /* EM_SETCUEBANNER */, TRUE,
                reinterpret_cast<LPARAM>(L"搜索应用名称或包名，回车启动…"));
            OldEditProc_ = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
                SearchEdit_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&PhoneAppDrawer::EditSubProc)));
            SetPropW(SearchEdit_, L"LRDrawer", this);

            ListBox_ = CreateWindowExW(
                0, L"LISTBOX", L"",
                WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                10, 50, 300, 360,
                Hwnd_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IdAppList)),
                GetModuleHandleW(nullptr), nullptr);
            if (DarkTheme_)
            {
                (void)SetWindowTheme(ListBox_, L"DarkMode_Explorer", nullptr);
                (void)SetWindowTheme(SearchEdit_, L"DarkMode_CFD", nullptr);
            }
            OldListProc_ = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
                ListBox_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&PhoneAppDrawer::ListSubProc)));
            SetPropW(ListBox_, L"LRDrawer", this);

            RebuildFonts(96);
            RebuildFilteredList();
        }

        ~PhoneAppDrawer()
        {
            if (Hwnd_)
            {
                DestroyWindow(Hwnd_);
                Hwnd_ = nullptr;
            }
            if (FontTitle_) DeleteObject(FontTitle_);
            if (FontSub_) DeleteObject(FontSub_);
            if (FontEdit_) DeleteObject(FontEdit_);
            if (BgBrush_) DeleteObject(BgBrush_);
            if (SurfaceBrush_) DeleteObject(SurfaceBrush_);
        }

        auto ShowAt(int ScreenX, int ScreenY, unsigned Dpi)
            -> void
        {
            if (!Hwnd_) return;
            if (Dpi != Dpi_ && Dpi >= 96)
            {
                RebuildFonts(Dpi);
            }
            const int W = Scale(324);
            const int H = Scale(436);

            RECT Work{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
            const POINT Anchor{ScreenX, ScreenY};
            if (HMONITOR Mon = MonitorFromPoint(Anchor, MONITOR_DEFAULTTONEAREST))
            {
                MONITORINFO Mi{sizeof(Mi)};
                if (GetMonitorInfoW(Mon, &Mi))
                {
                    Work = Mi.rcWork;
                }
            }
            int X = ScreenX - W + Scale(24);
            int Y = ScreenY + Scale(4);
            if (X < Work.left + 8) X = Work.left + 8;
            if (X + W > Work.right - 8) X = Work.right - W - 8;
            if (Y + H > Work.bottom - 8) Y = std::max<int>(Work.top + 8, ScreenY - H - Scale(4));

            SetWindowPos(Hwnd_, HWND_TOPMOST, X, Y, W, H, SWP_SHOWWINDOW);
            LayoutChildren(W, H);
            SetWindowTextW(SearchEdit_, L"");
            RebuildFilteredList();
            SetFocus(SearchEdit_);
        }

        auto Hide()
            -> void
        {
            if (Hwnd_ && IsWindowVisible(Hwnd_))
            {
                ShowWindow(Hwnd_, SW_HIDE);
            }
        }

        auto IsVisible() const
            -> bool
        {
            return Hwnd_ != nullptr && IsWindowVisible(Hwnd_) != FALSE;
        }

        auto SetApps(const std::vector<PhoneAppEntry>& Apps)
            -> void
        {
            AllApps_ = Apps;
            if (Hwnd_)
            {
                RebuildFilteredList();
            }
        }

    private:
        auto Scale(int Dip) const
            -> int
        {
            return MulDiv(Dip, static_cast<int>(Dpi_), 96);
        }

        static auto RegisterClassOnce()
            -> void
        {
            static bool Done = false;
            if (Done) return;
            WNDCLASSEXW Wc{};
            Wc.cbSize = sizeof(Wc);
            Wc.lpfnWndProc = &PhoneAppDrawer::WndProc;
            Wc.hInstance = GetModuleHandleW(nullptr);
            Wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            Wc.lpszClassName = DrawerClassName;
            RegisterClassExW(&Wc);
            Done = true;
        }

        auto RebuildFonts(unsigned Dpi)
            -> void
        {
            Dpi_ = Dpi;
            if (FontTitle_) DeleteObject(FontTitle_);
            if (FontSub_) DeleteObject(FontSub_);
            if (FontEdit_) DeleteObject(FontEdit_);
            FontTitle_ = CreateFontW(-Scale(13), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
            FontSub_ = CreateFontW(-Scale(11), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            FontEdit_ = CreateFontW(-Scale(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
            if (SearchEdit_) SendMessageW(SearchEdit_, WM_SETFONT, reinterpret_cast<WPARAM>(FontEdit_), TRUE);
            if (ListBox_)
            {
                SendMessageW(ListBox_, WM_SETFONT, reinterpret_cast<WPARAM>(FontTitle_), TRUE);
                SendMessageW(ListBox_, LB_SETITEMHEIGHT, 0, Scale(44));
            }
        }

        auto LayoutChildren(int W, int H)
            -> void
        {
            const int Pad = Scale(12);
            const int EditH = Scale(28);
            MoveWindow(SearchEdit_, Pad + Scale(4), Pad + Scale(3), W - Pad * 2 - Scale(8), EditH - Scale(4), TRUE);
            MoveWindow(ListBox_, Scale(10), Pad + EditH + Scale(10), W - Scale(20), H - (Pad + EditH + Scale(20)), TRUE);
        }

        auto RebuildFilteredList()
            -> void
        {
            if (!ListBox_) return;
            wchar_t FilterBuf[128]{};
            if (SearchEdit_)
            {
                GetWindowTextW(SearchEdit_, FilterBuf, 128);
            }
            const std::wstring Needle = LowerWide(FilterBuf);

            Rows_.clear();
            if (Needle.empty())
            {
                Rows_.push_back({L"⚡ 拉取手机当前前台应用", L"将手机正在使用的 App 投到独立虚拟屏", "__CURRENT__", true});
            }
            for (const auto& App : AllApps_)
            {
                std::wstring WLabel = Utf8ToWide(App.Label);
                std::wstring WSub = Utf8ToWide(App.Package);
                if (!Needle.empty())
                {
                    if (LowerWide(WLabel).find(Needle) == std::wstring::npos &&
                        LowerWide(WSub).find(Needle) == std::wstring::npos)
                    {
                        continue;
                    }
                }
                Rows_.push_back({std::move(WLabel), std::move(WSub), App.Component, false});
            }
            if (Rows_.empty() && AllApps_.empty())
            {
                Rows_.push_back({L"正在读取手机应用列表…", L"请稍候或点击拉取设置", "com.android.settings/.Settings", false});
            }

            SendMessageW(ListBox_, WM_SETREDRAW, FALSE, 0);
            SendMessageW(ListBox_, LB_RESETCONTENT, 0, 0);
            for (const auto& R : Rows_)
            {
                SendMessageW(ListBox_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(R.Label.c_str()));
            }
            if (!Rows_.empty())
            {
                SendMessageW(ListBox_, LB_SETCURSEL, 0, 0);
            }
            HoverIdx_ = -1;
            SendMessageW(ListBox_, WM_SETREDRAW, TRUE, 0);
            InvalidateRect(ListBox_, nullptr, TRUE);
        }

        auto ActivateIndex(int Idx)
            -> void
        {
            if (Idx < 0 || static_cast<std::size_t>(Idx) >= Rows_.size()) return;
            const std::string Comp = Rows_[static_cast<std::size_t>(Idx)].Component;
            Hide();
            if (OnSelect_ && !Comp.empty())
            {
                OnSelect_(Comp);
            }
        }

        static LRESULT CALLBACK EditSubProc(HWND Hwnd, UINT Msg, WPARAM WParam, LPARAM LParam)
        {
            auto* Self = reinterpret_cast<PhoneAppDrawer*>(GetPropW(Hwnd, L"LRDrawer"));
            if (!Self) return DefWindowProcW(Hwnd, Msg, WParam, LParam);
            if (Msg == WM_KEYDOWN)
            {
                if (WParam == VK_ESCAPE)
                {
                    Self->Hide();
                    return 0;
                }
                if (WParam == VK_RETURN)
                {
                    const int Sel = static_cast<int>(SendMessageW(Self->ListBox_, LB_GETCURSEL, 0, 0));
                    Self->ActivateIndex(Sel >= 0 ? Sel : 0);
                    return 0;
                }
                if (WParam == VK_DOWN || WParam == VK_UP)
                {
                    const int Count = static_cast<int>(SendMessageW(Self->ListBox_, LB_GETCOUNT, 0, 0));
                    if (Count > 0)
                    {
                        int Sel = static_cast<int>(SendMessageW(Self->ListBox_, LB_GETCURSEL, 0, 0));
                        Sel = (WParam == VK_DOWN) ? std::min(Count - 1, Sel + 1) : std::max(0, Sel - 1);
                        SendMessageW(Self->ListBox_, LB_SETCURSEL, static_cast<WPARAM>(Sel), 0);
                        InvalidateRect(Self->ListBox_, nullptr, FALSE);
                    }
                    return 0;
                }
            }
            return CallWindowProcW(Self->OldEditProc_, Hwnd, Msg, WParam, LParam);
        }

        static LRESULT CALLBACK ListSubProc(HWND Hwnd, UINT Msg, WPARAM WParam, LPARAM LParam)
        {
            auto* Self = reinterpret_cast<PhoneAppDrawer*>(GetPropW(Hwnd, L"LRDrawer"));
            if (!Self) return DefWindowProcW(Hwnd, Msg, WParam, LParam);
            if (Msg == WM_MOUSEMOVE)
            {
                const LRESULT Hit = SendMessageW(Hwnd, LB_ITEMFROMPOINT, 0, LParam);
                const int Idx = HIWORD(Hit) == 0 ? static_cast<int>(LOWORD(Hit)) : -1;
                if (Idx != Self->HoverIdx_)
                {
                    Self->HoverIdx_ = Idx;
                    InvalidateRect(Hwnd, nullptr, FALSE);
                }
            }
            else if (Msg == WM_LBUTTONUP)
            {
                const LRESULT Hit = SendMessageW(Hwnd, LB_ITEMFROMPOINT, 0, LParam);
                if (HIWORD(Hit) == 0)
                {
                    Self->ActivateIndex(static_cast<int>(LOWORD(Hit)));
                    return 0;
                }
            }
            else if (Msg == WM_KEYDOWN)
            {
                if (WParam == VK_ESCAPE)
                {
                    Self->Hide();
                    return 0;
                }
                if (WParam == VK_RETURN)
                {
                    const int Sel = static_cast<int>(SendMessageW(Hwnd, LB_GETCURSEL, 0, 0));
                    Self->ActivateIndex(Sel);
                    return 0;
                }
            }
            return CallWindowProcW(Self->OldListProc_, Hwnd, Msg, WParam, LParam);
        }

        static LRESULT CALLBACK WndProc(HWND Hwnd, UINT Msg, WPARAM WParam, LPARAM LParam)
        {
            auto* Self = reinterpret_cast<PhoneAppDrawer*>(GetWindowLongPtrW(Hwnd, GWLP_USERDATA));
            if (Msg == WM_NCCREATE)
            {
                auto* Cs = reinterpret_cast<CREATESTRUCTW*>(LParam);
                SetWindowLongPtrW(Hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(Cs->lpCreateParams));
                return DefWindowProcW(Hwnd, Msg, WParam, LParam);
            }
            if (!Self) return DefWindowProcW(Hwnd, Msg, WParam, LParam);

            switch (Msg)
            {
            case WM_ACTIVATE:
                if (LOWORD(WParam) == WA_INACTIVE)
                {
                    Self->Hide();
                }
                return 0;
            case WM_ERASEBKGND:
            {
                HDC Dc = reinterpret_cast<HDC>(WParam);
                RECT Rc{};
                GetClientRect(Hwnd, &Rc);
                FillRect(Dc, &Rc, Self->BgBrush_);
                // Draw clean rounded search input frame
                const int Pad = Self->Scale(12);
                const int EditH = Self->Scale(28);
                HPEN Pen = CreatePen(PS_SOLID, 1, Self->BorderColor_);
                HGDIOBJ OldPen = SelectObject(Dc, Pen);
                HGDIOBJ OldBrush = SelectObject(Dc, Self->SurfaceBrush_);
                RoundRect(Dc, Pad, Pad, Rc.right - Pad, Pad + EditH, Self->Scale(7), Self->Scale(7));
                SelectObject(Dc, OldBrush);
                SelectObject(Dc, OldPen);
                DeleteObject(Pen);
                return 1;
            }
            case WM_CTLCOLOREDIT:
            {
                HDC Dc = reinterpret_cast<HDC>(WParam);
                SetTextColor(Dc, Self->TextPrimary_);
                SetBkColor(Dc, Self->SurfaceColor_);
                return reinterpret_cast<LRESULT>(Self->SurfaceBrush_);
            }
            case WM_CTLCOLORLISTBOX:
            {
                HDC Dc = reinterpret_cast<HDC>(WParam);
                SetTextColor(Dc, Self->TextPrimary_);
                SetBkColor(Dc, Self->BgColor_);
                return reinterpret_cast<LRESULT>(Self->BgBrush_);
            }
            case WM_COMMAND:
                if (LOWORD(WParam) == IdSearchEdit && HIWORD(WParam) == EN_CHANGE)
                {
                    Self->RebuildFilteredList();
                    return 0;
                }
                break;
            case WM_DRAWITEM:
            {
                const auto* Dis = reinterpret_cast<const DRAWITEMSTRUCT*>(LParam);
                if (!Dis || Dis->CtlID != IdAppList || Dis->itemID == static_cast<UINT>(-1)) break;
                const auto Idx = static_cast<std::size_t>(Dis->itemID);
                if (Idx >= Self->Rows_.size()) break;
                const auto& Row = Self->Rows_[Idx];
                const bool Selected = (Dis->itemState & ODS_SELECTED) != 0;
                const bool Hovered = static_cast<int>(Dis->itemID) == Self->HoverIdx_;

                HBRUSH Fill = CreateSolidBrush((Selected || Hovered) ? Self->HoverColor_ : Self->BgColor_);
                FillRect(Dis->hDC, &Dis->rcItem, Fill);
                DeleteObject(Fill);

                SetBkMode(Dis->hDC, TRANSPARENT);
                RECT TitleRc = Dis->rcItem;
                TitleRc.left += Self->Scale(10);
                TitleRc.right -= Self->Scale(10);
                TitleRc.top += Self->Scale(4);
                TitleRc.bottom = TitleRc.top + Self->Scale(20);
                SelectObject(Dis->hDC, Self->FontTitle_);
                SetTextColor(Dis->hDC, Row.Pinned ? Self->AccentColor_ : Self->TextPrimary_);
                DrawTextW(Dis->hDC, Row.Label.c_str(), static_cast<int>(Row.Label.size()), &TitleRc,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

                RECT SubRc = Dis->rcItem;
                SubRc.left += Self->Scale(10);
                SubRc.right -= Self->Scale(10);
                SubRc.top = TitleRc.bottom;
                SubRc.bottom -= Self->Scale(3);
                SelectObject(Dis->hDC, Self->FontSub_);
                SetTextColor(Dis->hDC, Self->TextSub_);
                DrawTextW(Dis->hDC, Row.Sub.c_str(), static_cast<int>(Row.Sub.size()), &SubRc,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                return TRUE;
            }
            default:
                break;
            }
            return DefWindowProcW(Hwnd, Msg, WParam, LParam);
        }

        HWND Owner_ = nullptr;
        HWND Hwnd_ = nullptr;
        HWND SearchEdit_ = nullptr;
        HWND ListBox_ = nullptr;
        WNDPROC OldEditProc_ = nullptr;
        WNDPROC OldListProc_ = nullptr;
        bool DarkTheme_ = true;
        unsigned Dpi_ = 96;
        int HoverIdx_ = -1;
        COLORREF BgColor_ = 0;
        COLORREF SurfaceColor_ = 0;
        COLORREF BorderColor_ = 0;
        COLORREF TextPrimary_ = 0;
        COLORREF TextSub_ = 0;
        COLORREF HoverColor_ = 0;
        COLORREF AccentColor_ = 0;
        HBRUSH BgBrush_ = nullptr;
        HBRUSH SurfaceBrush_ = nullptr;
        HFONT FontTitle_ = nullptr;
        HFONT FontSub_ = nullptr;
        HFONT FontEdit_ = nullptr;
        std::vector<PhoneAppEntry> AllApps_;
        std::vector<DrawerRow> Rows_;
        std::function<void(std::string)> OnSelect_;
    };

    auto CreatePhoneAppDrawer(void* OwnerHwnd, bool DarkTheme,
        std::function<void(std::string Component)> OnSelect)
        -> std::shared_ptr<PhoneAppDrawer>
    {
        return std::make_shared<PhoneAppDrawer>(
            reinterpret_cast<HWND>(OwnerHwnd), DarkTheme, std::move(OnSelect));
    }

    auto ShowPhoneAppDrawer(PhoneAppDrawer* Drawer, int ScreenX, int ScreenY, unsigned Dpi)
        -> void
    {
        if (Drawer) Drawer->ShowAt(ScreenX, ScreenY, Dpi);
    }

    auto SetPhoneAppDrawerItems(PhoneAppDrawer* Drawer, const std::vector<PhoneAppEntry>& Apps)
        -> void
    {
        if (Drawer) Drawer->SetApps(Apps);
    }

    auto HidePhoneAppDrawer(PhoneAppDrawer* Drawer)
        -> void
    {
        if (Drawer) Drawer->Hide();
    }

    auto IsPhoneAppDrawerVisible(const PhoneAppDrawer* Drawer)
        -> bool
    {
        return Drawer != nullptr && Drawer->IsVisible();
    }
} // namespace lr::phone::detail
