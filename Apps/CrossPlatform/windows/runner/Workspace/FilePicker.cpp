#include "BridgeState.hpp"

#include "../SessionQualityWindow.hpp"
#include "../Utils.hpp"

#include <LanRemote/Platform/Windows/System.hpp>
#include "WorkspaceText.hpp"

#include <chrono>
#include <stdexcept>
#include <thread>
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

auto WorkspaceBridge::State::HandleSessionToolCommand(
    bool Displays, std::uint64_t OpenedGeneration, std::string_view Action, const workspace::Value* Payload)
    -> void
{
    const auto* Fields = Payload ? std::get_if<workspace::Map>(Payload) : nullptr;
    if (!Fields || !workspace::Provided(*Fields, "generation"))
    {
        throw std::runtime_error("会话已变化。");
    }
    const auto RequestGeneration = static_cast<std::uint64_t>(workspace::Integer(*Fields, "generation"));
    if (Displays)
    {
        static_cast<void>(RequireStreaming(RequestGeneration));
        const auto Info = Service_->Snapshot().Session;
        if (!Info.VideoTransition.empty() || Info.DisplayCommandPending)
        {
            throw std::runtime_error("请等待当前显示器操作完成。");
        }
        if (Action == "displaySelect")
        {
            const auto Id = workspace::Integer(*Fields, "id");
            if (Id < 1 || Id > 65535)
            {
                throw std::runtime_error("所选显示器不可用。");
            }
            Service_->SelectDisplay(static_cast<unsigned>(Id), RequestGeneration);
        }
        else
        {
            if (!Info.ManagedDisplays)
            {
                throw std::runtime_error("请升级被控端以使用虚拟屏。");
            }
            lr::DisplayCommand DisplayCmd;
            if (Action == "displayCreate")
            {
                DisplayCmd = {lr::DisplayAction::Create,
                    static_cast<unsigned>(workspace::Integer(*Fields, "width")),
                    static_cast<unsigned>(workspace::Integer(*Fields, "height")),
                    static_cast<unsigned>(workspace::Integer(*Fields, "refresh"))};
            }
            else if (Action == "displayRemove")
            {
                DisplayCmd.Action = lr::DisplayAction::Remove;
            }
            Service_->ManageDisplay(DisplayCmd, RequestGeneration);
        }
        return;
    }
    if (RequestGeneration != OpenedGeneration)
    {
        throw std::runtime_error("会话已变化，请重新打开画质设置。");
    }
    auto Args = *Fields;
    Args[workspace::Value("session")] = workspace::Value(true);
    ConfigureQuality(Args);
}

auto WorkspaceBridge::State::ApplySessionToolPane(bool Displays, HWND Pane, bool Restore)
    -> void
{
    if (!Viewer_)
    {
        return;
    }
    int Height = 492;
    if (Pane && Displays)
    {
        const auto Info = Service_->Snapshot().Session;
        const auto Inventory = Info.DisplayDevices;
        const bool CanCreate = Inventory && !Inventory->OwnedId &&
            (Inventory->Status == lr::DisplayStatus::Available ||
                Inventory->Status == lr::DisplayStatus::ModeRejected);
        Height = CanCreate ? 440 : 285;
    }
    Viewer_->SetToolPane(Pane, Restore && !Closing_, Height);
}

auto WorkspaceBridge::State::ShowSessionTool(bool Displays)
    -> void
{
    if (!Viewer_ || !Generation_ || ViewerEnded_ || Closing_)
    {
        return;
    }
    const auto Owner = GetParent(static_cast<HWND>(Viewer_->VideoHandle()));
    if (!Owner)
    {
        return;
    }
    if (QualityWindow_ && QualityWindow_->GetHandle())
    {
        if (ToolShowsDisplays_ == Displays)
        {
            QualityWindow_->Focus();
            return;
        }
        QualityWindow_.reset();
    }
    if (!Displays)
    {
        LocalAv1_ = lr::media::SupportsAv1Video(false, 1280, 720);
    }
    const auto OpenedGeneration = Generation_.load(std::memory_order_acquire);
    auto Tool = std::make_unique<SessionQualityWindow>(
        Owner, ExecutableDirectory() / L"data", OpenedGeneration, DarkMode_, Displays,
        [this] { return QualitySnapshot(); },
        [this, OpenedGeneration, Displays](std::string_view Action, const workspace::Value* Payload)
        {
            HandleSessionToolCommand(Displays, OpenedGeneration, Action, Payload);
        },
        [this, Displays](HWND Pane, bool Restore) { ApplySessionToolPane(Displays, Pane, Restore); });
    if (Tool->Open())
    {
        ToolShowsDisplays_ = Displays;
        QualityWindow_ = std::move(Tool);
    }
    else
    {
        MessageBoxW(Owner, Displays ? L"未能打开显示器面板。" : L"未能打开画质设置。", L"LanRemote",
            MB_OK | MB_ICONWARNING);
    }
}

auto WorkspaceBridge::State::CaptureViewerScreenshot()
    -> void
{
    if (!Generation_ || !Service_)
    {
        return;
    }
    const auto Still = Service_->CaptureScreenshot();
    if (!Still)
    {
        ClipboardNotice_ = L"截屏失败：当前画面尚未就绪";
        ClipboardNoticeUntil_ = lr::Clock::now() + std::chrono::seconds(3);
        Publish();
        return;
    }
    const auto Dest = workspace::MediaOutputDirectory(FOLDERID_Pictures) /
        (L"LanRemote_" + workspace::TimestampTag() + L".png");
    ClipboardNotice_ = L"正在后台保存截屏至 图片\\LanRemote…";
    ClipboardNoticeUntil_ = lr::Clock::now() + std::chrono::seconds(4);
    Publish();
    // 卸载 WIC PNG 编码与落盘至后台线程，零阻塞 Win32 UI 消息泵。
    std::thread([Still, Dest] { static_cast<void>(workspace::SaveVideoStillPng(*Still, Dest)); }).detach();
}

auto WorkspaceBridge::State::ToggleViewerRecording()
    -> void
{
    if (!Generation_ || !Service_)
    {
        return;
    }
    const auto Info = Service_->Snapshot().Session;
    if (Info.Recording)
    {
        Service_->StopRecording();
        ClipboardNotice_ = L"已保存录屏至 视频\\LanRemote";
        ClipboardNoticeUntil_ = lr::Clock::now() + std::chrono::seconds(4);
    }
    else
    {
        const auto Dest = workspace::MediaOutputDirectory(FOLDERID_Videos) /
            (L"LanRemote_" + workspace::TimestampTag() + L".mp4");
        if (Service_->StartRecording(Dest, Generation_))
        {
            ClipboardNotice_ = L"开始本地录屏 (MP4)…";
        }
        else
        {
            ClipboardNotice_ = L"无法启动录屏（MP4 封装器未就绪）";
        }
        ClipboardNoticeUntil_ = lr::Clock::now() + std::chrono::seconds(4);
    }
    Publish();
}
