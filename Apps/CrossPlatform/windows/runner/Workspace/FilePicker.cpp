#include "BridgeState.hpp"

#include "../Utils.hpp"

#include <LanRemote/Platform/Windows/System.hpp>
#include "WorkspaceText.hpp"

#include <stdexcept>
#include <utility>

namespace
{

    namespace win = lr::windows;

} // namespace

auto WorkspaceBridge::State::ShowWorkspace()
    -> void
{
    if (IsIconic(Window_))
    {
        ShowWindow(Window_, SW_RESTORE);
    }
    SetForegroundWindow(Window_);
}

auto WorkspaceBridge::State::DismissFilePicker() noexcept
    -> void
{
    if (!FilePicker_ || PickerDismissRequested_)
    {
        return;
    }
    PickerDismissRequested_ = true;
    const auto Popup = GetLastActivePopup(Window_);
    wchar_t ClassName[32]{};
    if (Popup != Window_ && GetWindow(Popup, GW_OWNER) == Window_ &&
        GetWindowThreadProcessId(Popup, nullptr) == GetCurrentThreadId() &&
        GetClassNameW(Popup, ClassName, static_cast<int>(std::size(ClassName))) &&
        std::wstring_view(ClassName) == L"#32770" && PostMessageW(Popup, WM_CLOSE, 0, 0))
    {
        TraceStartup("file.picker.cancel.posted");
        return;
    }
    const auto Dialog = FilePicker_;
    TraceStartup("file.picker.cancel");
    if (FAILED(Dialog->Close(HRESULT_FROM_WIN32(ERROR_CANCELLED))))
    {
        PickerDismissRequested_ = false;
        TraceStartup("file.picker.cancel.failed");
    }
    else
    {
        TraceStartup("file.picker.cancel.returned");
    }
}

auto WorkspaceBridge::State::DeferCloseForFilePicker() noexcept
    -> bool
{
    if (!FileDialog_)
    {
        return false;
    }
    // Shell 模态文件框期间会泵送主窗口消息；需等待对话框退出后再销毁工作区与通道。
    CloseAfterFilePicker_ = true;
    TraceStartup("file.picker.owner.close");
    DismissFilePicker();
    return true;
}

auto WorkspaceBridge::State::ChooseTransfer(const win::SessionInfo& Info, bool Receiving)
    -> void
{
    if (FileDialog_)
    {
        return;
    }
    if (!Info.File.Available || Info.Phase != lr::Phase::Streaming)
    {
        throw std::runtime_error("文件通道正在准备，请稍后再试。");
    }
    if (Receiving && Info.File.Phase != lr::FilePhase::Incoming)
    {
        throw std::runtime_error("文件请求已结束。");
    }
    FileDialog_ = true;
    PickerGeneration_ = Info.Generation;
    UpdateInputPause();

    struct ResumeGuard
    {
        State& Owner;

        ~ResumeGuard()
        {
            Owner.FilePicker_.Reset();
            Owner.PickerGeneration_ = 0;
            Owner.PickerDismissRequested_ = false;
            Owner.FileDialog_ = false;
            Owner.UpdateInputPause();
            if (Owner.CloseAfterFilePicker_)
            {
                PostMessageW(Owner.Window_, WorkspaceBridge::FinishClosing, 0, 0);
            }
        }
    } Guard{*this};

    ShowWorkspace();
    TraceStartup("file.picker.show.begin");
    const auto Path = workspace::SelectFile(
        Window_, Receiving ? std::optional(win::Wide(Info.File.Name)) : std::nullopt, FilePicker_,
        CloseAfterFilePicker_);
    if (!Path || CloseAfterFilePicker_)
    {
        return;
    }
    const auto Current = Service_->Snapshot().Session;
    if (Current.Phase != lr::Phase::Streaming || Current.Generation != Info.Generation)
    {
        throw std::runtime_error("会话在选择文件时重新连接，请打开本次会话的文件面板后重试。");
    }
    if (Receiving && (Current.File.Phase != lr::FilePhase::Incoming || Current.File.Id != Info.File.Id))
    {
        throw std::runtime_error("这次文件请求已结束，请让对方重新发送。");
    }
    if (Receiving)
    {
        Service_->ApproveFile(Path, Info.Generation, Info.File.Id);
    }
    else
    {
        Service_->OfferFile(*Path, Info.Generation);
    }
}

auto WorkspaceBridge::State::QueueFilePicker(const win::SessionInfo& Info, bool Receiving)
    -> void
{
    if (CloseAfterFilePicker_ || FileDialog_ || PendingFilePicker_)
    {
        return;
    }
    PendingFilePicker_ = workspace::FilePickerRequest{Info.Generation, Info.File.Id, Receiving};
    if (!PostMessageW(Window_, workspace::OpenFilePicker, 0, 0))
    {
        PendingFilePicker_.reset();
        throw std::runtime_error("无法打开文件选择器。");
    }
    TraceStartup(Receiving ? "file.picker.queued.save" : "file.picker.queued.open");
}

auto WorkspaceBridge::State::OpenPendingFilePicker()
    -> void
{
    const auto Request = std::exchange(PendingFilePicker_, std::nullopt);
    if (!Request)
    {
        return;
    }
    try
    {
        const auto Info = RequireStreaming(Request->Generation);
        if (Request->Receiving && Info.File.Id != Request->Id)
        {
            throw std::runtime_error("文件请求已结束。");
        }
        ChooseTransfer(Info, Request->Receiving);
    }
    catch (const std::exception& Error)
    {
        LocalStatus_ = win::Utf8(win::StatusText(Error.what()));
    }
    Wake_->Post();
}
