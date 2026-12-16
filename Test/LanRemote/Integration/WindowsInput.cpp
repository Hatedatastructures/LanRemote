#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Platform/Windows/Detail/Desktop/Pointer.hpp>
#include <LanRemote/Platform/Windows/Detail/Display/CcdTopology.hpp>
#include <LanRemote/Platform/Windows/Detail/SessionStyle.hpp>

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <random>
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

/** @brief db196cb 仅构造内存快照，验证已有屏幕可重排、移动，但不可消失或改变尺寸。 */
static auto CheckDisplaySnapshots(std::mt19937& Random) -> void
{
    namespace Ccd = lr::windows::detail;
    Ccd::DisplayConfiguration Before;
    const UINT Count = 1 + Random() % 10;
    for (UINT I = 0; I < Count; ++I)
    {
        auto& Path = Before.Paths.emplace_back();
        Path.flags = DISPLAYCONFIG_PATH_ACTIVE;
        Path.targetInfo.id = I / 2;
        Path.targetInfo.adapterId.LowPart = I % 2;
        Path.sourceInfo.id = I;
        Path.sourceInfo.modeInfoIdx = I;
        auto& Mode = Before.Modes.emplace_back();
        Mode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
        Mode.id = I;
        Mode.sourceMode.width = 800 + Random() % 3840;
        Mode.sourceMode.height = 600 + Random() % 2160;
    }
    auto Current = Before;
    const Ccd::Target Owned{{}, Count};
    auto& Added = Current.Paths.emplace_back();
    Added.flags = DISPLAYCONFIG_PATH_ACTIVE;
    Added.targetInfo.id = Owned.Id;
    for (auto& Mode : Current.Modes)
    {
        Mode.sourceMode.position.x = static_cast<LONG>(Random() % 20000) - 10000;
    }
    std::shuffle(Current.Paths.begin(), Current.Paths.end(), Random);
    Check(Ccd::KeepsExistingDisplays(Before, Current, Owned), "reordering lost a display");
    auto& Width = Current.Modes[Random() % Count].sourceMode.width;
    ++Width;
    Check(!Ccd::KeepsExistingDisplays(Before, Current, Owned), "changed resolution was ignored");
    --Width;
    for (auto& Path : Current.Paths)
    {
        if (Path.targetInfo.id != Owned.Id)
        {
            Path.flags = 0;
            Check(!Ccd::KeepsExistingDisplays(Before, Current, Owned), "missing display was ignored");
            Path.flags = DISPLAYCONFIG_PATH_ACTIVE;
        }
    }
}

/** @brief 最后一条有效坐标后可能只有黑边、离开、失焦或旧代次的冲刷消息。 */
static auto CheckPointerMoves() -> void
{
    namespace Desktop = lr::windows::detail;
    const auto Start = Clock::time_point{} + std::chrono::seconds(1);
    for (unsigned Gap = 1; Gap <= 1500; ++Gap)
    {
        for (const bool CanPost : {false, true})
        {
            Desktop::PointerMoves Moves;
            unsigned Posts = 0;
            const auto Post = [&]
            {
                ++Posts;
                return CanPost;
            };
            Moves.LastEmit = Start;
            const auto At = Start + std::chrono::microseconds(Gap);
            const bool Immediate = Moves.Queue({InputKind::Move, 1, 1}, At, Post);
            Check(Immediate == (Gap >= 1000 || !CanPost), "incorrect synchronous move fallback");
            if (Immediate)
            {
                Check(Moves.Pending && Moves.Pending->A == 1, "immediate move dropped");
                continue;
            }
            for (std::uint16_t X = 2; X <= 16; ++X)
            {
                Check(!Moves.Queue({InputKind::Move, X, 1}, At, Post), "burst flushed early");
            }
            Check(Posts == 1 && !Moves.OnMessage(false) && Moves.Posted, "stale flush consumed current move");
            Check(Moves.OnMessage(true) && Moves.Pending && Moves.Pending->A == 16,
                "last valid move dropped");
            Moves.Pending.reset();
            Check(!Moves.OnMessage(true), "duplicate move after delivery");
            Check(!Moves.Queue({InputKind::Move, 17, 1}, At, Post), "move not queued");
            Moves.Pending.reset(); // 按键同步取走坐标，但队列中仍有通知。
            Check(!Moves.Queue({InputKind::Move, 18, 1}, At, Post) && Posts == 2,
                "ordered click duplicated the flush message");
            Moves = {};
            Check(!Moves.OnMessage(false) && !Moves.Pending, "move survived focus loss");
        }
    }
}

/** @brief 0.6.39 前的触控序列中断可能导致后续实体鼠标一直被过滤。 */
static auto CheckInterruptedTouch(std::mt19937& Random) -> void
{
    TouchGesture Touch;
    const bool Trackpad = Random() % 2 != 0;
    const unsigned Id = Random() % 65534 + 1;
    const auto Sample = [&](unsigned Finger, TouchPhase Phase)
    {
        return Touch.Update({Finger, Phase, static_cast<int>(Random() % 800),
                                static_cast<int>(Random() % 600), Clock::time_point{}},
            {0, 0, 800, 600}, 144, Trackpad);
    };
    Sample(Id, TouchPhase::Down);
    if (Random() % 2)
    {
        Sample(Id + 1, TouchPhase::Down);
    }
    for (unsigned I = Random() % 10; I; --I)
    {
        Sample(Id, TouchPhase::Move);
    }
    unsigned Released = 0;
    const auto Release = [&]
    {
        ++Released;
        Touch.Reset();
    };
    namespace Desktop = lr::windows::detail;
    Check(Desktop::IgnoreMouse(true, 0, Touch, Release) &&
            Desktop::IgnoreMouse(false, 0xff515780u | (Random() & 127u), Touch, Release) && !Released &&
            Touch.Active(),
        "promoted mouse interrupted touch");
    Check(!Desktop::IgnoreMouse(false, 0, Touch, Release) && Released == 1 && !Touch.Active(),
        "physical mouse was suppressed after lost touch");
    Check(!Sample(Id, TouchPhase::Up).Count && !Sample(Id + 1, TouchPhase::Up).Count &&
            !Desktop::IgnoreMouse(false, 0, Touch, Release) && Released == 1,
        "late contact generated a second release or click");
}

/** @brief 随机裁剪和非对齐跨度与逐通道四舍五入对照，连同行尾和邻行一起检查。 */
static auto CheckBlendSpans(std::mt19937& Random) -> void
{
    using lr::windows::detail::GlassSurface;
    GlassSurface Canvas(nullptr, 67, 3, true, 0);
    Check(Canvas.Pixels != nullptr, "blend surface");
    const auto Size = Canvas.Stride * Canvas.Height;
    std::vector<std::uint32_t> Expected(Size);
    for (unsigned Trial = 0; Trial < 4096; ++Trial)
    {
        std::generate(Expected.begin(), Expected.end(), [&] { return Random(); });
        std::copy(Expected.begin(), Expected.end(), Canvas.Pixels);
        const auto X0 = static_cast<int>(Random() % 95) - 14;
        const auto X1 = static_cast<int>(Random() % 95) - 14;
        const auto Y = static_cast<int>(Random() % 5) - 1;
        const auto Color = Random() & 0x00ffffffu;
        const auto A = static_cast<std::uint8_t>(Trial);
        Canvas.BlendSpan(X0, X1, Y, Color, A);
        if (Y >= 0 && Y < Canvas.Height)
        {
            for (int X = std::max(X0, 0); X < std::min(X1, Canvas.Width); ++X)
            {
                auto& Pixel = Expected[Y * Canvas.Stride + X];
                const auto Blend = [&](unsigned C, unsigned Shift)
                {
                    const auto Background = (Pixel >> Shift) & 255u;
                    return ((C * A + 127u) / 255u + (Background * (255u - A) + 127u) / 255u) << Shift;
                };
                Pixel = Blend(255, 24) | Blend(GetRValue(Color), 16) | Blend(GetGValue(Color), 8) |
                    Blend(GetBValue(Color), 0);
            }
        }
        Check(std::equal(Expected.begin(), Expected.end(), Canvas.Pixels), "clipped blend changed pixels");
    }
}

/** @brief 0.6.9。内存画布上核对浅色和深色顶栏的可见文字，覆盖池化和嵌套绘制。 */
static auto CheckCaptionPixels() -> void
{
    using lr::windows::detail::GlassSurface;
    for (const bool Glass : {false, true})
        for (const bool Dark : {false, true})
            for (const auto Dpi : {96, 120, 144, 168, 192, 240, 288, 384})
            {
                const auto Px = [Dpi](int Value) { return MulDiv(Value, Dpi, 96); };
                const auto Colors = lr::windows::detail::SelectSessionPalette(Dark, false);
                GlassSurface Canvas(nullptr, Px(500), Px(34), Glass, Colors.Chrome);
                GlassSurface Nested(nullptr, 37, 19, false, Colors.Field);
                Check(Canvas.Pixels && Nested.Pixels && Canvas.Pixels != Nested.Pixels, "overlapping DIBs");
                const auto Font = CreateFontW(-Px(14), 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE,
                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                    DEFAULT_PITCH, L"Segoe UI");
                Check(Font != nullptr, "caption font");
                Canvas.RenderText(nullptr, Font, L"LanRemote   01:54:23   120 fps",
                    {Px(10), 0, Canvas.Width - 3 * Px(42), Canvas.Height}, Colors.Text,
                    DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
                GdiFlush();
                DeleteObject(Font);
                const auto Background = Glass ? 0u : GlassSurface::Premul(Colors.Chrome, 255);
                unsigned Ink = 0;
                for (int Y = 0; Y < Canvas.Height; ++Y)
                {
                    const auto* Row = Canvas.Pixels + Y * Canvas.Stride;
                    for (int X = 0; X < Canvas.Width; ++X)
                    {
                        const auto Alpha = Row[X] >> 24;
                        Check(Glass || Alpha == 255, "opaque title has alpha holes");
                        Ink += Alpha > 160 && Row[X] != Background;
                    }
                }
                Check(Ink >= 16, "title text is not visible after compositing");
            }
    std::cout << "32 caption layouts with visible text passed\n";
}

int main()
try
{
    CheckCaptionPixels();
    CheckPointerMoves();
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
    std::mt19937 Random(0x4c523532u);
    CheckBlendSpans(Random);
    for (int Trial = 0; Trial < 512; ++Trial)
    {
        CheckDisplaySnapshots(Random);
        CheckInterruptedTouch(Random);
        const auto X = static_cast<std::uint16_t>(Random());
        const auto Y = static_cast<std::uint16_t>(Random());
        Check(Injector.Apply({InputKind::Move, X, Y}, SecondScreen), "move failed");
        Check(Injector.Apply(Down, SecondScreen), "button press failed");
        InsertOnlyMove = true;
        const auto Start = Calls.size();
        Check(Injector.Apply(Up, SecondScreen) && Calls.size() == Start + 2 && Calls.back().size() == 1 &&
                Calls.back()[0].mi.dwFlags == MOUSEEVENTF_LEFTUP,
            "partial drag release lost button-up");
    }
    std::cout << "Win32 input replay passed for click, drag, wheel, clipping, raw relative mouse and "
                 "recovery on a secondary display.\n";
    return 0;
}
catch (const std::exception& Error)
{
    std::cerr << Error.what() << '\n';
    return 1;
}
