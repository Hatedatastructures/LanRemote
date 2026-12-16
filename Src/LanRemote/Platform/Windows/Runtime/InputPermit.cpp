#include "Runtime/State.hpp"

#include <LanRemote/Platform/Windows/Desktop.hpp>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>

namespace lr::windows::runtime
{
    InputPermit::InputPermit(std::function<void(Input)> Observer,
        const std::atomic_bool& LocalInteraction, SessionTool Tool, bool SecureDesktop)
        : Injector_(SecureDesktop ? InputDesktopScope::AuthorizedConsoleDesktop
                                  : InputDesktopScope::Default),
          Observer_(std::move(Observer)), LocalInteraction_(LocalInteraction), Tool_(Tool),
          SecureDesktop_(SecureDesktop)
    {
    }

    auto InputPermit::Enable(Rect Bounds)
        -> void
    {
        std::scoped_lock Lock(Mutex_);
        Active_ = Tool_ == SessionTool::Desktop;
        Screen_ = Bounds;
        MoveBlocked_ = false;
        RejectedActionUntil_ = {};
    }

    auto InputPermit::SetDisplay(unsigned Id, Rect Bounds)
        -> void
    {
        std::scoped_lock Lock(Mutex_);
        Displays_.insert_or_assign(Id, Bounds);
    }

    auto InputPermit::RemoveDisplay(unsigned Id)
        -> void
    {
        std::scoped_lock Lock(Mutex_);
        Displays_.erase(Id);
        if (Target_ == Id)
        {
            Injector_.ReleaseAll();
            WindowRouter_.Disarm();
        }
    }

    auto InputPermit::HandleForDisplay(Input Event, unsigned DisplayId)
        -> void
    {
        std::scoped_lock Lock(Mutex_);
        if (!Active_)
        {
            return;
        }
        if (Target_ != DisplayId)
        {
            Injector_.ReleaseAll();
            if (Observer_)
            {
                Observer_({InputKind::Release});
            }
            Target_ = DisplayId;
            MoveBlocked_ = false;
            RejectedActionUntil_ = {};
        }
        HandleLocked(Event);
    }

    auto InputPermit::Handle(Input Event)
        -> void
    {
        std::scoped_lock Lock(Mutex_);
        if (!Active_)
        {
            return;
        }
        if (Event.Kind == InputKind::DisplayTarget)
        {
            if (Target_ != Event.A)
            {
                Injector_.ReleaseAll();
                if (Observer_)
                {
                    Observer_({InputKind::Release});
                }
                Target_ = Event.A;
                MoveBlocked_ = false;
                RejectedActionUntil_ = {};
            }
            return;
        }
        HandleLocked(Event);
    }

    auto InputPermit::HandleLocked(Input Event)
        -> void
    {
        const auto Display = Displays_.find(Target_);
        if (Target_ && Display == Displays_.end() && Event.Kind != InputKind::Release)
        {
            return;
        }
        if (Event.Kind == InputKind::Move || Event.Kind == InputKind::RelativeMove ||
            Event.Kind == InputKind::RawRelativeMove || Event.Kind == InputKind::Touch)
        {
            ++Moves_;
        }
        if (Event.Kind == InputKind::Button)
        {
            ++Buttons_;
        }
        if (Event.Kind == InputKind::Gamepad)
        {
            if (!LocalInteraction_)
            {
                Gamepads_.Apply(Event);
            }
            return;
        }
        if (LocalInteraction_)
        {
            Injector_.ReleaseAll();
            Gamepads_.ReleaseAll();
            return;
        }
        if (Observer_)
        {
            Observer_(Event);
            return;
        }
        const bool IsLaunchTrigger = (Event.Kind == InputKind::Button && Event.B != 0) ||
            (Event.Kind == InputKind::Key && (Event.B & 1u) != 0) ||
            (Event.Kind == InputKind::Touch && ((Event.A >> 12) & 0xFu) == 1u);
        if (IsLaunchTrigger)
        {
            if (Target_ != 0 && Display != Displays_.end())
            {
                WindowRouter_.ArmForDisplay(Display->second);
            }
            else
            {
                WindowRouter_.Disarm();
            }
        }
        bool IntegrityBlocked = false;
        const bool Applied = Injector_.Apply(Event,
            Display == Displays_.end() ? Screen_ : Display->second, &IntegrityBlocked);
        if (Event.Kind == InputKind::Move || Event.Kind == InputKind::RelativeMove ||
            Event.Kind == InputKind::RawRelativeMove)
        {
            MoveBlocked_ = !Applied;
        }
        else if ((Event.Kind == InputKind::Button && (Event.B || !Applied)) ||
            (Event.Kind == InputKind::Key && (Event.B & 1)) || Event.Kind == InputKind::Wheel ||
            Event.Kind == InputKind::Text)
        {
            RejectedActionUntil_ = Applied ? Clock::time_point{} : Clock::now() + InputRejectionNotice;
            LastActionIntegrityBlocked_ = IntegrityBlocked;
        }
    }

    auto InputPermit::Release()
        -> void
    {
        std::scoped_lock Lock(Mutex_);
        if (Observer_ && Active_)
        {
            Observer_({InputKind::Release});
        }
        else
        {
            Injector_.ReleaseAll();
        }
        Gamepads_.ReleaseAll();
    }

    auto InputPermit::Disable()
        -> void
    {
        std::scoped_lock Lock(Mutex_);
        if (Observer_ && Active_)
        {
            Observer_({InputKind::Release});
        }
        Active_ = false;
        WindowRouter_.Disarm();
        Injector_.ReleaseAll();
        Gamepads_.ReleaseAll();
    }

    auto InputPermit::ReadStatus()
        -> Status
    {
        bool IsActive = false;
        bool HasObserver = false;
        bool IsMoveBlocked = false;
        bool IsRejectedAction = false;
        bool IsIntegrityBlocked = false;
        std::uint64_t MoveCount = 0;
        std::uint64_t ButtonCount = 0;
        {
            std::scoped_lock Lock(Mutex_);
            IsActive = Active_;
            HasObserver = static_cast<bool>(Observer_);
            IsMoveBlocked = MoveBlocked_;
            IsRejectedAction = Active_ && RejectedActionUntil_ > Clock::now();
            IsIntegrityBlocked = LastActionIntegrityBlocked_;
            MoveCount = Moves_;
            ButtonCount = Buttons_;
        }
        // 在锁外检测桌面状态与系统弹窗（OpenInputDesktop/GetForegroundWindow/WindowFromPoint），
        // 避免心跳轮询阻塞高频 FastInputReceiver 线程获取 Permit->Mutex_。
        const auto DesktopUnavailable = IsActive && !HasObserver && (SecureDesktop_
            ? ReadActiveDesktop() == ActiveDesktop::Unavailable
            : !UserDesktopActive());
        const bool Covered = IsActive && Injector_.CoveredBySystemPrompt();
        return {IsActive && (IsMoveBlocked || IsRejectedAction || DesktopUnavailable), Covered,
            IsActive && LocalInteraction_, IsRejectedAction && IsIntegrityBlocked, MoveCount,
            ButtonCount};
    }
} // namespace lr::windows::runtime

namespace lr::windows
{
    auto DesktopService::State::EnqueueInput(Input Event, std::uint64_t Generation, unsigned Display)
        -> void
    {
        if (!Generation || Generation != InputGeneration.load(std::memory_order_acquire))
        {
            return;
        }
        {
            std::scoped_lock Guard(InputMutex);
            if (Generation != InputGeneration.load(std::memory_order_acquire))
            {
                return;
            }
            if (QueuedGeneration != Generation)
            {
                PendingInput.clear();
                InputOverflow = false;
                QueuedGeneration = Generation;
            }
            if (InputOverflow)
            {
                return;
            }
            runtime::InputRoute::Delivery Route{false};
            if (FastInputActiveGen == Generation && FastInputActiveSender)
            {
                Route = FastRoute.Send(*FastInputActiveSender, Event, Display);
                if (Route.Sent)
                {
                    return;
                }
            }
            const auto PushOne = [&](Input Item)
            {
                if (!PendingInput.empty() && PendingInput.back().Display == Display)
                {
                    if (MergePointerMove(PendingInput.back().Event, Item))
                    {
                        return;
                    }
                    if (Item.Kind == InputKind::Release &&
                        PendingInput.back().Event.Kind == InputKind::Move)
                    {
                        PendingInput.pop_back();
                    }
                }
                if (PendingInput.size() >= runtime::MaxQueuedInput)
                {
                    InputOverflow = true;
                }
                else
                {
                    PendingInput.push_back({Item, Display});
                }
            };
            if (Route.Before)
            {
                PushOne(*Route.Before);
            }
            if (!InputOverflow)
            {
                PushOne(Event);
            }
            if (InputScheduled)
            {
                return;
            }
            InputScheduled = true;
        }
        Post([this] { DrainInput(); });
    }

    auto DesktopService::State::DrainInput()
        -> void
    {
        const auto Generation = InputGeneration.load(std::memory_order_acquire);
        if (!Generation || !Active || !Active->Media || Active->Stopped ||
            Active->Info.Generation != Generation)
        {
            std::scoped_lock Guard(InputMutex);
            PendingInput.clear();
            InputOverflow = false;
            InputScheduled = false;
            InputBackpressureSince.reset();
            return;
        }
        // Yield to signaling and other work even if the viewer keeps producing input.
        for (unsigned Sent = 0;; ++Sent)
        {
            if (Sent == 64)
            {
                Post([this] { DrainInput(); });
                return;
            }
            QueuedInput Next{};
            {
                std::scoped_lock Guard(InputMutex);
                if (QueuedGeneration != Generation || (PendingInput.empty() && !InputOverflow))
                {
                    InputScheduled = false;
                    InputBackpressureSince.reset();
                    return;
                }
                if (InputOverflow)
                {
                    break;
                }
                Next = PendingInput.front();
                PendingInput.pop_front();
            }
            const auto& [Event, Display] = Next;
            if (Event.Kind == InputKind::CaptureCursor)
            {
                if (Active->Media->Send(Event) == media::InputSendResult::Sent)
                {
                    InputBackpressureSince.reset();
                    Active->CaptureCursorVisible = Event.A != 0;
                }
                continue;
            }
            if (Display)
            {
                const auto Stream =
                    std::ranges::find(Active->Info.DisplayStreams, Display, &DisplayStreamInfo::Id);
                if (!Active->DisplaySurfaces.contains(Display) ||
                    Stream == Active->Info.DisplayStreams.end() || !Stream->Video.Frames ||
                    !Stream->Error.empty())
                {
                    continue;
                }
            }
            auto Result = media::InputSendResult::Sent;
            if (Active->InputTarget != Display)
            {
                Result = Active->Media->Send(
                    {InputKind::DisplayTarget, static_cast<std::uint16_t>(Display)});
                if (Result == media::InputSendResult::Sent)
                {
                    Active->InputTarget = Display;
                }
            }
            if (Result == media::InputSendResult::Sent)
            {
                Result = Active->Media->Send(Event);
            }
            if (Result == media::InputSendResult::Sent)
            {
                InputBackpressureSince.reset();
                continue;
            }
            if (Result != media::InputSendResult::Backpressured)
            {
                break;
            }
            const auto Now = Clock::now();
            if (!InputBackpressureSince)
            {
                InputBackpressureSince = Now;
            }
            if (Now - *InputBackpressureSince >= runtime::InputBackpressureWait)
            {
                break;
            }
            {
                std::scoped_lock Guard(InputMutex);
                auto Combined = Event;
                if (!PendingInput.empty() && PendingInput.front().Display == Display &&
                    MergePointerMove(Combined, PendingInput.front().Event))
                {
                    PendingInput.front().Event = Combined;
                }
                else if (PendingInput.size() < runtime::MaxQueuedInput)
                {
                    PendingInput.push_front(Next);
                }
                else
                {
                    InputOverflow = true;
                }
            }
            InputRetry.expires_after(runtime::InputRetryDelay);
            InputRetry.async_wait(
                [this](const boost::system::error_code& Error)
                {
                    if (!Error)
                    {
                        Post([this] { DrainInput(); });
                    }
                });
            return;
        }
        BeginInputRecovery(*Active, runtime::InputBackedUp);
        std::scoped_lock Guard(InputMutex);
        InputScheduled = false;
    }

    auto DesktopService::State::BeginInputRecovery(runtime::Session& Current, std::string_view Reason)
        -> void
    {
        if (Current.InputRecoverySince)
        {
            return;
        }
        Current.InputRecoverySince = Clock::now();
        Current.Info.MediaRecovering = true;
        InputGeneration.store(0, std::memory_order_release);
        InputBackpressureSince.reset();
        {
            std::scoped_lock Guard(InputMutex);
            FastRoute = {};
            PendingInput.clear();
            InputOverflow = false;
        }
        Status = Reason;
        if (Current.QualityWake)
        {
            Current.QualityWake->cancel();
        }
        Update();
    }
} // namespace lr::windows
