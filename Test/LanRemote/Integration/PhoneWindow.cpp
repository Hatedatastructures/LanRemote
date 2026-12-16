/** @file
 * @brief 7f693b6 与 e0294fb。创建真实但不可见的窗口，检查标题、子控件和关闭回调。
 */
#include <LanRemote/PhoneControl/Detail/PhoneWire.hpp>

#include <windows.h>

#include <atomic>
#include <iostream>
#include <random>
#include <string>

namespace
{
    std::atomic<unsigned> Disabled{0};

    // 在创建窗口的线程上插入普通的渲染子控件。始终不调用系统 ShowWindow。
    BOOL WINAPI Hidden(HWND Window, int Command)
    {
        if (Command != SW_SHOWNORMAL)
            return FALSE;
        const auto Stage = FindWindowExW(Window, nullptr, L"LanRemote.PhoneControlStage", nullptr);
        if (!Stage)
            return FALSE;
        for (int I = 0; I < 4; ++I)
        {
            const auto Child = CreateWindowExW(0, L"STATIC", L"test", WS_CHILD, 0, 0, I + 1, I + 1, Stage,
                nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!Child)
                return FALSE;
            if (!IsWindowEnabled(Child))
                ++Disabled;
            DestroyWindow(Child);
        }
        return FALSE;
    }
} // namespace

extern "C"
{
    decltype(&::ShowWindow) __imp_ShowWindow = Hidden;
}

int main()
{
    using namespace lr::phone::detail;
    std::mt19937 Random(0x4c52574e);
    for (unsigned I = 0; I < 32; ++I)
    {
        const auto Name = L"平板 · " + std::to_wstring(I) + std::wstring(Random() % 241, L'A' + I % 26);
        std::atomic<unsigned> Closed{0};
        PhoneWindowCallbacks Callbacks;
        Callbacks.OnClosed = [&] { ++Closed; };
        auto Window = CreatePhoneWindow(Name, I % 2 == 0, std::move(Callbacks));
        const auto Stage = static_cast<HWND>(PhoneWindowRenderHwnd(Window));
        const auto Parent = Stage ? GetParent(Stage) : nullptr;
        wchar_t Text[512]{};
        const bool Correct = Parent && !IsWindowVisible(Parent) && IsWindowEnabled(Stage) &&
            GetWindowTextW(Parent, Text, 512) > 0 && Text == L"LanRemote 手机远控 · " + Name;
        ClosePhoneWindow(Window);
        ClosePhoneWindow(Window);
        if (!Correct || Closed != 1 || PhoneWindowRenderHwnd(Window) || Disabled != (I + 1) * 4)
        {
            std::cerr << "Phone window mismatch at " << I << ", title " << Correct << ", closed " << Closed
                      << ", disabled " << Disabled << '\n';
            return 1;
        }
    }
    std::cout << "32 hidden phone titles, 128 child controls, single close notification passed\n";
}
