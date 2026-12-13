#include <LanRemote/Platform/Windows/Desktop.hpp>

#include <windows.h>

#include <iostream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace
{

    using namespace lr;
    using namespace lr::windows;

    constexpr Rect SecondScreen{-1600, 200, 1600, 900};
    constexpr Input Down{InputKind::Button, 1, 1}, Up{InputKind::Button, 1, 0}, Wheel{InputKind::Wheel, 120};
    const auto AppWindow = reinterpret_cast<HWND>(UINT_PTR{1});
    const auto PromptWindow = reinterpret_cast<HWND>(UINT_PTR{2});
    std::vector<std::vector<INPUT>> Calls;
    POINT HitPoint{};
    bool PromptVisible = false;
    bool FailNextMove = false;
    bool InsertOnlyMove = false;
    bool RejectRelease = false;
    bool ClipToPrimary = false;
    DWORD TargetIntegrity = SECURITY_MANDATORY_MEDIUM_RID;
    const auto TargetProcess = reinterpret_cast<HANDLE>(UINT_PTR{3});
    const auto SenderToken = reinterpret_cast<HANDLE>(UINT_PTR{4});
    const auto TargetToken = reinterpret_cast<HANDLE>(UINT_PTR{5});
    constexpr DWORD TargetProcessId = 0xfffffffe;
    SID SenderSid{SID_REVISION, 1, SECURITY_MANDATORY_LABEL_AUTHORITY, {SECURITY_MANDATORY_MEDIUM_RID}};
    SID TargetSid{SID_REVISION, 1, SECURITY_MANDATORY_LABEL_AUTHORITY, {SECURITY_MANDATORY_MEDIUM_RID}};

    UINT WINAPI QueueInput(UINT Count, LPINPUT Events, int Size)
    {
        if (Size != sizeof(INPUT))
            return 0;
        Calls.emplace_back(Events, Events + Count);
        if (std::exchange(FailNextMove, false))
            return 0;
        if (Count == 2 && std::exchange(InsertOnlyMove, false))
            return 1;
        if (RejectRelease && Events[Count - 1].mi.dwFlags == MOUSEEVENTF_LEFTUP)
            return 0;
        return Count;
    }

    int WINAPI DesktopMetric(int Metric)
    {
        switch (Metric)
        {
        case SM_XVIRTUALSCREEN:
            return -1600;
        case SM_CXVIRTUALSCREEN:
            return 3520;
        case SM_CYVIRTUALSCREEN:
            return 1100;
        default:
            return 0;
        }
    }

    BOOL WINAPI ReadCursor(LPPOINT Value)
    {
        *Value = {64, 64};
        return TRUE;
    }

    BOOL WINAPI ReadClip(LPRECT Value)
    {
        *Value = {ClipToPrimary ? 0 : -1600, 0, 1920, 1100};
        return TRUE;
    }

    HWND WINAPI HitTest(POINT Point)
    {
        HitPoint = Point;
        return PromptVisible ? PromptWindow : AppWindow;
    }

    HWND WINAPI ReadForeground()
    {
        return AppWindow;
    }

    int WINAPI ReadClassName(HWND Window, LPWSTR Value, int Capacity)
    {
        return lstrlenW(lstrcpynW(Value,
            Window == PromptWindow ? L"Shell_SystemDim" : L"FLUTTER_RUNNER_WIN32_WINDOW", Capacity));
    }

    DWORD WINAPI ReadWindowProcess(HWND, LPDWORD ProcessId)
    {
        *ProcessId = TargetProcessId;
        return 1;
    }

    HANDLE WINAPI ReadProcess(DWORD, BOOL, DWORD ProcessId)
    {
        return ProcessId == TargetProcessId ? TargetProcess : nullptr;
    }

    BOOL WINAPI ReadToken(HANDLE Process, DWORD, PHANDLE Token)
    {
        *Token = Process == TargetProcess ? TargetToken : SenderToken;
        return TRUE;
    }

    BOOL WINAPI ReadTokenData(HANDLE Token, TOKEN_INFORMATION_CLASS Class, LPVOID Output, DWORD Size,
        LPDWORD Written)
    {
        if (Class == TokenUIAccess && Size == sizeof(DWORD))
        {
            *static_cast<DWORD*>(Output) = FALSE;
            *Written = sizeof(DWORD);
            return TRUE;
        }
        if (Class != TokenIntegrityLevel || Size < sizeof(TOKEN_MANDATORY_LABEL))
            return FALSE;
        TargetSid.SubAuthority[0] = TargetIntegrity;
        auto* Result = static_cast<TOKEN_MANDATORY_LABEL*>(Output);
        Result->Label = {Token == TargetToken ? &TargetSid : &SenderSid, SE_GROUP_INTEGRITY};
        *Written = sizeof(TOKEN_MANDATORY_LABEL);
        return TRUE;
    }

    BOOL WINAPI CloseFixtureHandle(HANDLE)
    {
        return TRUE;
    }

    BOOL WINAPI ReadImage(HANDLE, DWORD, LPWSTR, PDWORD)
    {
        return FALSE;
    }

    void Check(bool Passed, const char* Description)
    {
        if (!Passed)
            throw std::runtime_error(Description);
    }

} // namespace

extern "C"
{
    decltype(&::SendInput) __imp_SendInput = QueueInput;
    decltype(&::GetSystemMetrics) __imp_GetSystemMetrics = DesktopMetric;
    decltype(&::GetCursorPos) __imp_GetCursorPos = ReadCursor;
    decltype(&::GetClipCursor) __imp_GetClipCursor = ReadClip;
    decltype(&::WindowFromPoint) __imp_WindowFromPoint = HitTest;
    decltype(&::GetForegroundWindow) __imp_GetForegroundWindow = ReadForeground;
    decltype(&::GetClassNameW) __imp_GetClassNameW = ReadClassName;
    decltype(&::GetWindowThreadProcessId) __imp_GetWindowThreadProcessId = ReadWindowProcess;
    decltype(&::OpenProcess) __imp_OpenProcess = ReadProcess;
    decltype(&::OpenProcessToken) __imp_OpenProcessToken = ReadToken;
    decltype(&::GetTokenInformation) __imp_GetTokenInformation = ReadTokenData;
    decltype(&::CloseHandle) __imp_CloseHandle = CloseFixtureHandle;
    decltype(&::QueryFullProcessImageNameW) __imp_QueryFullProcessImageNameW = ReadImage;
}

namespace lr::windows
{
    bool UserDesktopActive()
    {
        return true;
    }
} // namespace lr::windows

int main()
try
{
    InputInjector Injector;
    Check(!Injector.Apply(Down, SecondScreen) && Calls.empty(),
        "the primary desktop received a tap for the second screen");
    FailNextMove = true;
    Check(!Injector.Apply({InputKind::Move, 0, 0}, SecondScreen), "failed movement was reported as accepted");
    Check(Injector.Apply(Down, SecondScreen) && HitPoint.x == -1600 && HitPoint.y == 200,
        "the pending target was lost before clicking the workspace on a negative-coordinate display");
    Check(Calls.back().size() == 2 && (Calls.back()[0].mi.dwFlags & MOUSEEVENTF_VIRTUALDESK) &&
            Calls.back()[1].mi.dwFlags == MOUSEEVENTF_LEFTDOWN,
        "the checked move and press were not ordered together");
    Check(Injector.Apply({InputKind::Move, 65535, 65535}, SecondScreen) &&
            (Calls.back().front().mi.dwFlags & MOUSEEVENTF_MOVE) &&
            !(Calls.back().front().mi.dwFlags & MOUSEEVENTF_MOVE_NOCOALESCE),
        "intermediate drag move should allow OS coalescing to prevent high-Hz drag lag");
    const auto DragEnd = Calls.back().front().mi;
    FailNextMove = true;
    Check(!Injector.Apply({InputKind::Move, 65535, 65535}, SecondScreen),
        "failed drag move was reported as accepted");
    Check(Injector.Apply(Up, SecondScreen) && Calls.back().size() == 2 &&
            Calls.back()[0].mi.dx == DragEnd.dx && Calls.back()[0].mi.dy == DragEnd.dy &&
            (Calls.back()[0].mi.dwFlags & MOUSEEVENTF_MOVE_NOCOALESCE) &&
            Calls.back()[1].mi.dwFlags == MOUSEEVENTF_LEFTUP,
        "the drag did not finish at the final pointer position");
    Check(Injector.Apply(Wheel, SecondScreen) && HitPoint.x == -1 && HitPoint.y == 1099 &&
            Calls.back().size() == 2 && Calls.back()[1].mi.dwFlags == MOUSEEVENTF_WHEEL,
        "the wheel did not carry the latest target");
    const auto Before = Calls.size();
    ClipToPrimary = true;
    Check(!Injector.Apply(Down, SecondScreen) && !Injector.Apply(Wheel, SecondScreen) &&
            Calls.size() == Before,
        "a clipped click or scroll escaped the selected display");
    ClipToPrimary = false;
    PromptVisible = true;
    Check(Injector.CoveredBySystemPrompt() && Injector.Apply(Down, SecondScreen) &&
            Injector.Apply(Wheel, SecondScreen) && Calls.size() == Before,
        "input reached the Windows security overlay");
    PromptVisible = false;
    Check(!Injector.CoveredBySystemPrompt() && Injector.Apply(Down, SecondScreen) &&
            Injector.Apply(Up, SecondScreen),
        "workspace input did not resume after the prompt disappeared");
    Check(Injector.Apply(Down, SecondScreen), "the drag did not start before the cursor was clipped");
    ClipToPrimary = true;
    Check(Injector.Apply(Up, SecondScreen) && Calls.back().size() == 1 &&
            Calls.back()[0].mi.dwFlags == MOUSEEVENTF_LEFTUP,
        "cursor clipping left a button held");
    ClipToPrimary = false;
    Check(Injector.Apply(Down, SecondScreen), "the drag did not start before a partially inserted release");
    const auto BeforePartial = Calls.size();
    InsertOnlyMove = true;
    Check(Injector.Apply(Up, SecondScreen) && Calls.size() == BeforePartial + 2 &&
            Calls[BeforePartial].size() == 2 && Calls.back().size() == 1 &&
            Calls.back()[0].mi.dwFlags == MOUSEEVENTF_LEFTUP,
        "partial insertion did not retry the button release");
    Check(Injector.Apply(Down, SecondScreen), "could not start the click before rejecting its release");
    RejectRelease = true;
    Check(!Injector.Apply(Up, SecondScreen) && !Injector.Apply(Down, SecondScreen) &&
            Calls.back().size() == 1 && Calls.back()[0].mi.dwFlags == MOUSEEVENTF_LEFTUP,
        "a second click overtook a release Windows rejected");
    RejectRelease = false;
    const auto BeforeRecovery = Calls.size();
    Check(Injector.Apply(Down, SecondScreen) && Calls.size() == BeforeRecovery + 2 &&
            Calls[BeforeRecovery][0].mi.dwFlags == MOUSEEVENTF_LEFTUP &&
            Calls.back()[1].mi.dwFlags == MOUSEEVENTF_LEFTDOWN && Injector.Apply(Up, SecondScreen),
        "the next click did not recover the rejected release");
    bool IntegrityBlocked = false;
    const auto BeforeElevated = Calls.size();
    TargetIntegrity = SECURITY_MANDATORY_HIGH_RID;
    Check(!Injector.Apply(Down, SecondScreen, &IntegrityBlocked) && IntegrityBlocked &&
            Calls.size() == BeforeElevated,
        "a medium-integrity receiver did not report the elevated window's input restriction");
    TargetIntegrity = SECURITY_MANDATORY_MEDIUM_RID;
    Check(Injector.Apply(Down, SecondScreen, &IntegrityBlocked) && !IntegrityBlocked &&
            Injector.Apply(Up, SecondScreen),
        "normal-window input did not resume after the integrity restriction");
    // 验证游戏沉浸模式的原始相对鼠标位移直接注入原生 MOUSEEVENTF_MOVE（不带绝对坐标与边界夹紧）。
    const auto BeforeRawMove = Calls.size();
    Check(Injector.Apply({InputKind::RawRelativeMove, static_cast<std::uint16_t>(-120), 45}, SecondScreen) &&
            Calls.size() == BeforeRawMove + 1 && Calls.back().size() == 1 &&
            Calls.back()[0].mi.dwFlags == MOUSEEVENTF_MOVE && Calls.back()[0].mi.dx == -120 &&
            Calls.back()[0].mi.dy == 45,
        "RawRelativeMove did not inject native relative MOUSEEVENTF_MOVE");
    std::cout << "Win32 input replay passed for click, drag, wheel, clipping, raw relative mouse and "
                 "recovery on a secondary display.\n";
    return 0;
}
catch (const std::exception& Error)
{
    std::cerr << Error.what() << '\n';
    return 1;
}
