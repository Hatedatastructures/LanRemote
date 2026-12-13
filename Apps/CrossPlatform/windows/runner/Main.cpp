#include <flutter/dart_project.h>
#include <flutter/flutter_view_controller.h>
#include <windows.h>
#include <timeapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cwchar>

#include <LanRemote/Platform/Windows/InstalledReceiver.hpp>
#include <LanRemote/Platform/Windows/System.hpp>
#include "FlutterWindow.hpp"
#include "Utils.hpp"

namespace win = lr::windows;

namespace
{
    constexpr wchar_t SingleInstanceGlobalMutex[] = L"Global\\LanRemote.DesktopClient.SingleInstance";
    constexpr wchar_t SingleInstanceLocalMutex[] = L"Local\\LanRemote.DesktopClient.SingleInstance";
    constexpr wchar_t SingleInstanceActivateMessage[] = L"LanRemote.DesktopClient.Activate";
    constexpr wchar_t FlutterWindowClass[] = L"FLUTTER_RUNNER_WIN32_WINDOW";

    struct WindowSearch
    {
        DWORD SelfPid = 0;
        DWORD TargetPid = 0;
        HWND WorkspaceWindow = nullptr;
        bool FoundReceiverWorker = false;
    };

    BOOL CALLBACK InspectTopWindow(HWND Hwnd, LPARAM Context)
    {
        auto& Search = *reinterpret_cast<WindowSearch*>(Context);
        DWORD OwnerPid = 0;
        GetWindowThreadProcessId(Hwnd, &OwnerPid);
        if (!OwnerPid || OwnerPid == Search.SelfPid)
        {
            return TRUE;
        }
        if (Search.TargetPid && OwnerPid != Search.TargetPid)
        {
            return TRUE;
        }
        wchar_t ClassName[64]{};
        if (!GetClassNameW(Hwnd, ClassName, static_cast<int>(std::size(ClassName))) ||
            wcscmp(ClassName, FlutterWindowClass) != 0)
        {
            return TRUE;
        }
        wchar_t Title[128]{};
        GetWindowTextW(Hwnd, Title, static_cast<int>(std::size(Title)));
        if (wcscmp(Title, win::WorkspaceWindowTitle) == 0)
        {
            Search.WorkspaceWindow = Hwnd;
            return FALSE;
        }
        if (wcscmp(Title, win::ReceiverWindowTitle) == 0)
        {
            Search.FoundReceiverWorker = true;
        }
        return TRUE;
    }

    auto FindWorkspaceWindow(DWORD SelfPid, DWORD TargetPid = 0) noexcept -> HWND
    {
        WindowSearch Search{SelfPid, TargetPid, nullptr, false};
        EnumWindows(InspectTopWindow, reinterpret_cast<LPARAM>(&Search));
        return Search.WorkspaceWindow;
    }

    /// 检查是否已有其他 LanRemote.exe 桌面客户端进程在运行（兼容旧版本或不同目录绿色版）。
    auto FindOtherClientProcess(DWORD SelfPid) noexcept -> DWORD
    {
        const std::unique_ptr<void, decltype(&CloseHandle)> Snapshot(
            CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0), CloseHandle);
        if (!Snapshot || Snapshot.get() == INVALID_HANDLE_VALUE)
        {
            return 0;
        }
        PROCESSENTRY32W Entry{};
        Entry.dwSize = sizeof(Entry);
        for (BOOL Ok = Process32FirstW(Snapshot.get(), &Entry); Ok; Ok = Process32NextW(Snapshot.get(), &Entry))
        {
            if (Entry.th32ProcessID == SelfPid || _wcsicmp(Entry.szExeFile, L"LanRemote.exe") != 0)
            {
                continue;
            }
            DWORD Session = 0;
            if (ProcessIdToSessionId(Entry.th32ProcessID, &Session) && Session == 0)
            {
                continue;
            }
            // 仅排除内置 SYSTEM 接收工作进程（窗口标题为 LanRemote Receiver），其余任何版本的客户端均视为重复实例。
            WindowSearch Search{SelfPid, Entry.th32ProcessID, nullptr, false};
            EnumWindows(InspectTopWindow, reinterpret_cast<LPARAM>(&Search));
            if (Search.FoundReceiverWorker && !Search.WorkspaceWindow)
            {
                continue;
            }
            return Entry.th32ProcessID;
        }
        return 0;
    }

    auto ActivateExistingClient(DWORD SelfPid, DWORD KnownPid) noexcept -> void
    {
        const UINT ActivateMsg = RegisterWindowMessageW(SingleInstanceActivateMessage);
        HWND Existing = FindWorkspaceWindow(SelfPid, KnownPid);
        if (!Existing && KnownPid)
        {
            Existing = FindWorkspaceWindow(SelfPid, 0);
        }
        if (!Existing)
        {
            // 若旧实例仍在启动初始化窗口中，短暂等待再唤醒一次。
            for (int Attempt = 0; Attempt < 6 && !Existing; ++Attempt)
            {
                Sleep(50);
                Existing = FindWorkspaceWindow(SelfPid, 0);
            }
        }
        if (!Existing)
        {
            return;
        }
        DWORD OwnerPid = 0;
        GetWindowThreadProcessId(Existing, &OwnerPid);
        if (OwnerPid)
        {
            AllowSetForegroundWindow(OwnerPid);
        }
        if (ActivateMsg)
        {
            PostMessageW(Existing, ActivateMsg, 0, 0);
        }
        // 同步直接恢复显示并置顶，兼容尚未处理自定义激活消息的旧版客户端或托盘隐藏窗口。
        ShowWindow(Existing, IsIconic(Existing) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(Existing);
    }

    auto AcquireSingleInstanceGuard(DWORD SelfPid, DWORD& ExistingPid) noexcept
        -> std::unique_ptr<void, decltype(&CloseHandle)>
    {
        HANDLE Mutex = CreateMutexW(nullptr, FALSE, SingleInstanceGlobalMutex);
        DWORD Error = GetLastError();
        if (!Mutex && Error == ERROR_ACCESS_DENIED)
        {
            Mutex = OpenMutexW(SYNCHRONIZE, FALSE, SingleInstanceGlobalMutex);
            if (Mutex)
            {
                CloseHandle(Mutex);
                ExistingPid = FindOtherClientProcess(SelfPid);
                return {nullptr, CloseHandle};
            }
            Mutex = CreateMutexW(nullptr, FALSE, SingleInstanceLocalMutex);
            Error = GetLastError();
        }
        if (Mutex && Error == ERROR_ALREADY_EXISTS)
        {
            CloseHandle(Mutex);
            ExistingPid = FindOtherClientProcess(SelfPid);
            return {nullptr, CloseHandle};
        }
        std::unique_ptr<void, decltype(&CloseHandle)> Guard(Mutex, CloseHandle);
        // 额外跨版本检测：即便已有未加锁的旧版本/绿色版 LanRemote.exe 正在运行，也禁止双开。
        if (const DWORD OtherPid = FindOtherClientProcess(SelfPid))
        {
            ExistingPid = OtherPid;
            return {nullptr, CloseHandle};
        }
        if (const HWND OtherWindow = FindWorkspaceWindow(SelfPid))
        {
            DWORD OwnerPid = 0;
            GetWindowThreadProcessId(OtherWindow, &OwnerPid);
            ExistingPid = OwnerPid;
            return {nullptr, CloseHandle};
        }
        return Guard;
    }
} // namespace

int APIENTRY wWinMain(_In_ HINSTANCE Instance, _In_opt_ HINSTANCE Prev, _In_ wchar_t* CommandLine,
    _In_ int ShowCommand)
{
    struct ScopedTimerResolution
    {
        bool Active = false;
        ScopedTimerResolution() noexcept { Active = (timeBeginPeriod(1) == TIMERR_NOERROR); }
        ~ScopedTimerResolution() noexcept { if (Active) timeEndPeriod(1); }
    } const HighResTimer;
    ::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    auto Arguments = GetCommandLineArguments();
    std::unique_ptr<void, decltype(&CloseHandle)> Stop(nullptr, CloseHandle);
    std::unique_ptr<void, decltype(&CloseHandle)> NetworkChanged(nullptr, CloseHandle);
    const bool Worker = Arguments.size() == 1 && Arguments.front().starts_with(win::ReceiverWorkerOption);
    const bool AutoRun = !Worker && std::ranges::find(Arguments, "--auto-run") != Arguments.end();
    if (AutoRun)
    {
        std::erase(Arguments, "--auto-run");
    }
    if (Worker)
    {
        const auto Name =
            win::Wide(std::string_view(Arguments.front()).substr(win::ReceiverWorkerOption.size()));
        DWORD Session = 0;
        if (!win::IsLocalSystem() || !win::IsInstalledReceiverDirectory(ExecutableDirectory()) ||
            !ProcessIdToSessionId(GetCurrentProcessId(), &Session) || !Session ||
            !Name.starts_with(win::ReceiverStopPrefix))
            return ERROR_ACCESS_DENIED;
        Stop.reset(OpenEventW(SYNCHRONIZE, FALSE, Name.c_str()));
        if (!Stop)
            return ERROR_ACCESS_DENIED;
        const auto ChangedName = Name + win::ReceiverNetworkSuffix;
        NetworkChanged.reset(OpenEventW(SYNCHRONIZE, FALSE, ChangedName.c_str()));
        Arguments = {"--installed-receiver"};
    }
    else if (win::IsLocalSystem() || std::ranges::find(Arguments, "--installed-receiver") != Arguments.end())
    {
        return ERROR_ACCESS_DENIED;
    }
    if (Worker &&
        !SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32))
        return ERROR_ACCESS_DENIED;

    std::unique_ptr<void, decltype(&CloseHandle)> SingleInstance(nullptr, CloseHandle);
    if (!Worker)
    {
        const DWORD SelfPid = GetCurrentProcessId();
        DWORD ExistingPid = 0;
        SingleInstance = AcquireSingleInstanceGuard(SelfPid, ExistingPid);
        if (!SingleInstance)
        {
            if (!AutoRun)
            {
                ActivateExistingClient(SelfPid, ExistingPid);
            }
            return EXIT_SUCCESS;
        }
    }
    TraceStartup("main.enter");
    // Attach to console when present (e.g., 'flutter run') or create a
    // new console when running with a debugger.
    if (!::AttachConsole(ATTACH_PARENT_PROCESS) && ::IsDebuggerPresent())
    {
        CreateAndAttachConsole();
    }
    TraceStartup("main.console.done");

    // Initialize COM, so that it is available for use in the library and/or
    // plugins.
    ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    TraceStartup("main.com.done");

    flutter::DartProject Project((ExecutableDirectory() / L"data").wstring());

    Project.set_dart_entrypoint_arguments(std::move(Arguments));

    FlutterWindow Window(Project, Worker, AutoRun);
    TraceStartup("main.window.begin");
    if (!Window.CreateWorkspace(Worker ? win::ReceiverWindowTitle : win::WorkspaceWindowTitle))
    {
        ::CoUninitialize();
        return EXIT_FAILURE;
    }
    Window.SetQuitOnClose(true);
    TraceStartup("main.pump.ready");

    ::MSG Msg{};
    if (Worker)
    {
        const HANDLE Events[]{Stop.get(), NetworkChanged.get()};
        const DWORD Count = NetworkChanged ? 2 : 1;
        for (;;)
        {
            const DWORD Ready = MsgWaitForMultipleObjectsEx(Count, Events, INFINITE,
                QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (Ready == WAIT_OBJECT_0 + 1 && NetworkChanged)
            {
                SendMessageW(Window.GetHandle(), WorkspaceBridge::ReceiverNetworkChanged, 0, 0);
                continue;
            }
            if (Ready != WAIT_OBJECT_0 + Count)
            {
                break;
            }
            while (PeekMessageW(&Msg, nullptr, 0, 0, PM_REMOVE))
            {
                if (Msg.message == WM_QUIT)
                    break;
                TranslateMessage(&Msg);
                DispatchMessage(&Msg);
                if (WaitForSingleObject(Stop.get(), 0) == WAIT_OBJECT_0)
                    break;
            }
            if (Msg.message == WM_QUIT)
                break;
        }
    }
    else
    {
        while (::GetMessage(&Msg, nullptr, 0, 0) > 0)
        {
            ::TranslateMessage(&Msg);
            ::DispatchMessage(&Msg);
        }
    }
    Window.Destroy();

    ::CoUninitialize();
    return EXIT_SUCCESS;
}
