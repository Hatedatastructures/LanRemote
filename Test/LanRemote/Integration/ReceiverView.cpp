#include "ReceiverView.hpp"
#include <LanRemote/Platform/Windows/InstalledReceiver.hpp>

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace
{
    namespace Win = lr::windows;

    struct View
    {
        ReceiverView* Page = nullptr;
        bool IsReceiver = false;
    };

    auto CALLBACK HandleWindow(HWND Window, UINT Message, WPARAM Parameter, LPARAM Value) -> LRESULT
    {
        const auto* Current = reinterpret_cast<const View*>(GetWindowLongPtrW(Window, GWLP_USERDATA));
        if (!Current)
        {
            return DefWindowProcW(Window, Message, Parameter, Value);
        }
        auto& Page = *Current->Page;
        if (Current->IsReceiver && Message == Win::TrackReceiverMessage())
        {
            Page.Bind(reinterpret_cast<HWND>(Parameter));
            return 0;
        }
        if (Current->IsReceiver && Message == Win::ShowReceiverMessage())
        {
            Page.Bind(reinterpret_cast<HWND>(Parameter));
            ShowWindow(Window, SW_SHOWNOACTIVATE);
            Page.Publish(true);
            return 0;
        }
        if (Current->IsReceiver && Message == WM_CLOSE)
        {
            ShowWindow(Window, SW_HIDE);
            Page.Publish(false);
            return 0;
        }
        if (!Current->IsReceiver && Page.HandleMessage(Message, Parameter, Value))
        {
            return 0;
        }
        return DefWindowProcW(Window, Message, Parameter, Value);
    }

    void Require(bool Condition, const char* Error)
    {
        if (!Condition)
        {
            throw std::runtime_error(Error);
        }
    }

    template <typename Predicate>
    void WaitFor(Predicate Ready, const char* Error)
    {
        const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < Deadline)
        {
            MSG Event{};
            while (PeekMessageW(&Event, nullptr, 0, 0, PM_REMOVE))
            {
                DispatchMessageW(&Event);
            }
            if (Ready())
            {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        throw std::runtime_error(Error);
    }

    void CheckReceiverView()
    {
        const auto Instance = GetModuleHandleW(nullptr);
        WNDCLASSW Class{};
        Class.lpfnWndProc = HandleWindow;
        Class.hInstance = Instance;
        Class.lpszClassName = Win::WorkspaceWindowClass;
        Require(RegisterClassW(&Class) != 0, "could not register fixture windows");
        const auto MakeWindow = [Instance](const wchar_t* Title)
        {
            return CreateWindowExW(WS_EX_TOOLWINDOW, Win::WorkspaceWindowClass, Title, WS_POPUP, -32000,
                -32000, 100, 100, nullptr, nullptr, Instance, nullptr);
        };
        const auto Main = MakeWindow(Win::WorkspaceWindowTitle);
        const auto Receiver = MakeWindow(Win::ReceiverWindowTitle);
        Require(Main && Receiver, "could not create fixture windows");
        ReceiverView HomePage(Main);
        ReceiverView ReceiverPage(Receiver);
        View MainView{&HomePage, false};
        View AdminView{&ReceiverPage, true};
        SetWindowLongPtrW(Main, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&MainView));
        SetWindowLongPtrW(Receiver, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&AdminView));
        ShowWindow(Main, SW_SHOWNOACTIVATE);
        HomePage.Track();
        Require(HomePage.Open(), "could not open protected receiver view");
        const auto IsReceiving = [&] { return IsWindowVisible(Receiver) && !IsWindowVisible(Main); };
        const auto OnMain = [&] { return IsWindowVisible(Main) && !IsWindowVisible(Receiver); };
        WaitFor(IsReceiving, "both windows remain visible");
        PostMessageW(Receiver, WM_CLOSE, 0, 0);
        WaitFor(OnMain, "leaving the receiver view did not restore the main window");

        Require(HomePage.Open(), "could not reopen protected receiver view");
        WaitFor(IsReceiving, "reopening the receiver view did not hide the main window");
        DestroyWindow(Receiver);
        WaitFor(OnMain, "losing the receiver window did not restore the main window");
        DestroyWindow(Main);
    }
} // namespace

auto main() -> int
{
    try
    {
        CheckReceiverView();
        return 0;
    }
    catch (const std::exception& Error)
    {
        std::cerr << Error.what() << '\n';
        return 1;
    }
}
