#pragma once

#include <flutter/binary_messenger.h>
#include <windows.h>

#include <memory>

class WorkspaceBridge
{
public:
    static constexpr UINT FinishClosing = WM_APP + 0x154;
    static constexpr UINT ReceiverNetworkChanged = WM_APP + 0x156;

    WorkspaceBridge(flutter::BinaryMessenger* Messenger, HWND Window, bool Receiver = false);
    ~WorkspaceBridge();
    bool DeferCloseForFilePicker() noexcept;
    void ShowReceiver(bool Visible, HWND Workspace = nullptr) noexcept;
    bool ReceiverViewVisible() const noexcept;
    void HandleMessage(UINT Message, WPARAM Parameter, LPARAM Value) noexcept;

private:
    struct State;
    std::unique_ptr<State> Implementation;
};
