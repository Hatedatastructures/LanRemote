#ifndef RUNNER_FLUTTER_WINDOW_H_
#define RUNNER_FLUTTER_WINDOW_H_

#include <flutter/dart_project.h>
#include <flutter/flutter_view_controller.h>

#include <memory>

#include "Win32Window.hpp"
#include "WindowChrome.hpp"
#include "WorkspaceBridge.hpp"

// A window that does nothing but host a Flutter view.
class FlutterWindow : public Win32Window
{
public:
    // Creates a new FlutterWindow hosting a Flutter view running |project|.
    explicit FlutterWindow(const flutter::DartProject& Project, bool Receiver = false, bool StartHidden = false);
    virtual ~FlutterWindow();

protected:
    // Win32Window:
    bool OnCreate() override;
    void OnDestroy() override;
    LRESULT MessageHandler(HWND Window, UINT const Message, WPARAM const Wparam,
        LPARAM const Lparam) noexcept override;

private:
    auto AddTrayIcon() noexcept
        -> bool;
    auto RemoveTrayIcon() noexcept
        -> void;
    auto ShowTrayMenu() noexcept
        -> void;
    auto OpenWorkspace() noexcept
        -> void;

    // The project to run.
    flutter::DartProject Project;
    bool Receiver;
    bool StartHidden_ = false;

    // The Flutter instance hosted by this window.
    std::unique_ptr<flutter::FlutterViewController> FlutterController;
    std::unique_ptr<WorkspaceBridge> Workspace;
    std::unique_ptr<WindowChrome> Chrome;
    UINT TaskbarCreated_ = 0;
    UINT ActivateMessage_ = 0;
    bool TrayIcon_ = false;
    HWND TrayWindow_ = nullptr;
};

#endif // RUNNER_FLUTTER_WINDOW_H_
