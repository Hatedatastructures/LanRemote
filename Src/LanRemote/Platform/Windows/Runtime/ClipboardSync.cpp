#include "Runtime/State.hpp"

#include <LanRemote/Core/AsyncRuntime.hpp>
#include <LanRemote/Platform/Windows/Desktop.hpp>

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <optional>
#include <span>
#include <utility>

namespace lr::windows
{
    auto DesktopService::State::ClipboardStagingRoot() const
        -> std::filesystem::path
    {
        if (!Options.ClipboardStagingRoot.empty())
        {
            return Options.ClipboardStagingRoot;
        }
        return runtime::DefaultClipboardStagingRoot(
            DiagnosticPath.parent_path(), Options.ManagedReceiver);
    }

    auto DesktopService::State::HasClipboard() const
        -> bool
    {
        return Options.ClipboardOwner || (Options.TestReadClipboard && Options.TestWriteClipboard);
    }

    auto DesktopService::State::ReadClipboard() const
        -> ClipboardContent
    {
        return Options.TestReadClipboard ? Options.TestReadClipboard()
                                         : ReadTextClipboard(Options.ClipboardOwner);
    }

    auto DesktopService::State::WriteClipboard(std::span<const std::uint8_t> Text,
        bool ProtectMedia) const
        -> ClipboardResult
    {
        return Options.TestWriteClipboard ? Options.TestWriteClipboard(Text)
                                          : WriteTextClipboard(Options.ClipboardOwner, Text, ProtectMedia);
    }

    auto DesktopService::State::InspectTextClipboard() const
        -> std::optional<Bytes>
    {
        auto Content = ReadClipboard();
        if (Content.Result == ClipboardResult::Empty)
        {
            return Bytes{};
        }
        if (Content.Result != ClipboardResult::Success)
        {
            return {};
        }
        return std::move(Content.Text);
    }

    auto DesktopService::State::StopClipboardSync(runtime::Session& Current)
        -> void
    {
        ++Current.SyncRevision;
        Current.Info.ClipboardSync = false;
        Current.ObservedLocal.reset();
        Current.ObservedRemote.reset();
        Current.LastSyncedClipboardHash.reset();
        Current.CopyUntil = {};
        if (auto Resume = std::exchange(Current.ResumePaste, {}))
        {
            Resume(false);
        }
    }

    auto DesktopService::State::ClipboardForeground(void* Surface) const
        -> bool
    {
        if (LocalInteraction)
        {
            return false;
        }
        if (Options.TestReadClipboard)
        {
            return true;
        }
        const auto Foreground = GetForegroundWindow();
        const auto Matches = [Foreground](void* Target)
        {
            return Target && GetAncestor(static_cast<HWND>(Target), GA_ROOT) == Foreground;
        };
        return Foreground && UserDesktopActive() && (Matches(Surface) ||
            (Active && std::ranges::any_of(Active->DisplaySurfaces,
                [&](const auto& Item) { return Matches(Item.second); })));
    }

    auto DesktopService::State::AutomaticClipboard(runtime::Session& Current, void* Surface) const
        -> std::optional<runtime::ClipboardRequest>
    {
        const auto Now = Clock::now();
        if (!Current.Info.ClipboardSync || Now < Current.NextClipboardSample ||
            !ClipboardForeground(Surface))
        {
            return {};
        }
        Current.NextClipboardSample = Now + (Now < Current.CopyUntil
                ? std::chrono::milliseconds(45) : std::chrono::milliseconds(350));
        auto Local = InspectTextClipboard();
        if (!Local)
        {
            return {};
        }
        const bool Changed = Current.ObservedLocal && *Current.ObservedLocal != *Local;
        if (Changed)
        {
            Current.CopyUntil = {};
        }
        Current.ObservedLocal = *Local;
        if (Changed && !Local->empty() && Now >= Current.CopyUntil)
        {
            return runtime::ClipboardRequest{
                false, {ClipboardResult::Success, std::move(*Local)}, Current.SyncRevision, {}};
        }
        return runtime::ClipboardRequest{
            true, {ClipboardResult::Success, {}}, Current.SyncRevision, std::move(Local), Surface};
    }

    auto DesktopService::State::HandleClipboard(runtime::Session& Current, const Message& Request)
        -> asio::awaitable<void>
    {
        if (!Current.Info.ClipboardSupported ||
            (Request.Kind == Kind::ClipboardRead ? !Request.Body.empty()
                                                 : !ValidClipboardText(Request.Body)))
        {
            throw ProtocolError("invalid clipboard request");
        }
        ClipboardContent Reply{ClipboardResult::Denied, {}};
        if (Current.Ready && !Current.Stopped && Current.Info.ClipboardAllowed &&
            (Options.TestReadClipboard || InputDesktopIsDefault()))
        {
            if (Request.Kind == Kind::ClipboardRead)
            {
                Reply = ReadClipboard();
            }
            else
            {
                Reply.Result = WriteClipboard(Request.Body, true);
            }
        }
        Bytes Payload{static_cast<std::uint8_t>(Reply.Result)};
        Payload.insert(Payload.end(), Reply.Text.begin(), Reply.Text.end());
        co_await Current.Wire->Write(Kind::ClipboardReply, std::move(Payload), runtime::WireWait);
    }

    auto DesktopService::State::HandleRichClipboardPoll(runtime::Session& Current,
        const Message& Request)
        -> asio::awaitable<void>
    {
        if (!Current.RichClipboardSupported || !Current.Info.ClipboardAllowed || !Current.Ready ||
            Current.Stopped || (!Options.TestReadClipboard && !InputDesktopIsDefault()))
        {
            co_await Current.Wire->Write(Kind::ClipboardMeta, Bytes{0}, runtime::WireWait);
            co_return;
        }
        std::optional<Digest> PeerKnownHash;
        if (Request.Body.size() == Digest{}.size())
        {
            Digest Hash{};
            std::ranges::copy(Request.Body, Hash.begin());
            PeerKnownHash = Hash;
        }
        else if (!Request.Body.empty())
        {
            throw ProtocolError("invalid clipboard poll request");
        }
        const auto Seq = ClipboardSequence();
        if (Seq != Current.LastClipboardSeq)
        {
            // 卸载到独立计算池执行目录遍历与 SHA-256，严禁阻塞网络 I/O 线程
            auto* Owner = Options.ClipboardOwner;
            auto Captured = co_await AsyncRuntime::CoRunCompute(
                AsyncRuntime::Shared().ComputePool(),
                [Owner] { return CaptureRichClipboard(Owner); });
            if (!Captured.Busy)
            {
                Current.LastClipboardSeq = Seq;
                Current.PendingHostRichClipboard = std::move(Captured);
            }
        }
        if (!Current.PendingHostRichClipboard ||
            Current.PendingHostRichClipboard->Kind == ClipboardPayloadKind::Empty ||
            (PeerKnownHash && Current.PendingHostRichClipboard->Hash == *PeerKnownHash) ||
            Current.LastSyncedClipboardHash == Current.PendingHostRichClipboard->Hash)
        {
            co_await Current.Wire->Write(Kind::ClipboardMeta, Bytes{0}, runtime::WireWait);
            co_return;
        }
        const auto Snapshot = *Current.PendingHostRichClipboard;
        co_await Current.Wire->Write(
            Kind::ClipboardMeta, EncodeClipboardMeta(Snapshot), runtime::WireWait);
        const auto Ack = co_await Current.Wire->Read(runtime::WireWait);
        if (Ack.Kind != Kind::ClipboardAck || Ack.Body.size() != 1 || Ack.Body[0] > 1)
        {
            throw ProtocolError("invalid clipboard ack");
        }
        if (Ack.Body[0] == 1)
        {
            co_await SendRichClipboard(*Current.Wire, Snapshot, runtime::WireWait);
            Current.LastSyncedClipboardHash = Snapshot.Hash;
        }
    }

    auto DesktopService::State::HandleRichClipboardMeta(runtime::Session& Current,
        const Message& Request)
        -> asio::awaitable<void>
    {
        const auto Meta = DecodeClipboardMeta(Request.Body);
        if (!Current.RichClipboardSupported || !Current.Info.ClipboardAllowed || !Current.Ready ||
            Current.Stopped || Meta.Kind == ClipboardPayloadKind::Empty ||
            (!Options.TestReadClipboard && !InputDesktopIsDefault()) ||
            Current.LastSyncedClipboardHash == Meta.Hash)
        {
            co_await Current.Wire->Write(Kind::ClipboardAck, Bytes{0}, runtime::WireWait);
            co_return;
        }
        co_await Current.Wire->Write(Kind::ClipboardAck, Bytes{1}, runtime::WireWait);
        const bool Applied = co_await ReceiveRichClipboard(*Current.Wire, Meta,
            ClipboardStagingRoot(), Options.ManagedReceiver, Options.ClipboardOwner,
            runtime::WireWait, [&Current] {
                return Current.Ready && !Current.Stopped && Current.Info.ClipboardAllowed && InputDesktopIsDefault();
            });
        if (Applied)
        {
            Current.LastClipboardSeq = ClipboardSequence();
            Current.LastSyncedClipboardHash = Meta.Hash;
            Current.PendingHostRichClipboard.reset();
        }
    }

    auto DesktopService::State::SyncRichClipboard(runtime::Session& Current, void* Surface)
        -> asio::awaitable<void>
    {
        const auto Now = Clock::now();
        if (!Current.RichClipboardSupported || !Current.Info.ClipboardSync || !Options.ClipboardOwner ||
            LocalInteraction || !InputDesktopIsDefault())
        {
            co_return;
        }
        const auto Seq = ClipboardSequence();
        if (Current.CopySequence != Seq)
        {
            Current.CopyUntil = {};
        }
        const bool Copying = Now < Current.CopyUntil;
        const bool Foreground = ClipboardForeground(Surface);
        if ((!Foreground && !Copying) ||
            (!Current.ResumePaste && !Copying && Now < Current.NextRichClipboardPoll))
        {
            co_return;
        }
        const auto Revision = Current.SyncRevision;
        Current.NextRichClipboardPoll = Now + std::chrono::milliseconds(250);

        // 用户在远端刚复制时，先等目标程序更新，避免把主控端的旧文本反向推回。
        if (Foreground && !Copying)
        {
            if (Seq != Current.LastClipboardSeq)
            {
                auto* Owner = Options.ClipboardOwner;
                const auto Local = co_await AsyncRuntime::CoRunCompute(
                    AsyncRuntime::Shared().ComputePool(),
                    [Owner] { return CaptureRichClipboard(Owner); });
                if (Current.Stopped || !Current.Info.ClipboardSync || Current.SyncRevision != Revision ||
                    !ClipboardForeground(Surface) || ClipboardSequence() != Seq ||
                    Clock::now() < Current.CopyUntil || Local.Busy)
                {
                    co_return;
                }
                Current.LastClipboardSeq = Seq;
                if (Local.Kind != ClipboardPayloadKind::Empty &&
                    Current.LastSyncedClipboardHash != Local.Hash)
                {
                    co_await Current.Wire->Write(
                        Kind::ClipboardMeta, EncodeClipboardMeta(Local), runtime::WireWait);
                    const auto Ack = co_await Current.Wire->Read(runtime::WireWait);
                    if (Ack.Kind != Kind::ClipboardAck || Ack.Body.size() != 1 || Ack.Body[0] > 1)
                    {
                        throw ProtocolError("invalid clipboard push ack");
                    }
                    if (Ack.Body[0] == 1)
                    {
                        co_await SendRichClipboard(*Current.Wire, Local, runtime::WireWait);
                        Current.LastSyncedClipboardHash = Local.Hash;
                    }
                    co_return;
                }
            }
        }

        if (Current.ResumePaste && !Copying)
        {
            co_return;
        }
        // 普通轮询限于前台。刚按下复制键后，短暂允许本次文本回读完成。
        Bytes PollBody;
        if (Current.LastSyncedClipboardHash)
        {
            PollBody.assign(Current.LastSyncedClipboardHash->begin(),
                Current.LastSyncedClipboardHash->end());
        }
        co_await Current.Wire->Write(Kind::ClipboardPoll, std::move(PollBody), runtime::WireWait);
        const auto MetaFrame = co_await Current.Wire->Read(runtime::WireWait);
        if (MetaFrame.Kind != Kind::ClipboardMeta)
        {
            throw ProtocolError("expected clipboard metadata");
        }
        const auto Meta = DecodeClipboardMeta(MetaFrame.Body);
        if (Meta.Kind == ClipboardPayloadKind::Empty)
        {
            co_return;
        }
        const auto MayApply = [this, &Current, Surface, Seq, Revision, Text = Meta.Kind == ClipboardPayloadKind::Text]
        {
            const bool FinishingCopy = Text && Clock::now() < Current.CopyUntil && Seq == Current.CopySequence;
            return !Current.Stopped && Current.Info.ClipboardSync && Current.SyncRevision == Revision &&
                !LocalInteraction && InputDesktopIsDefault() && ClipboardSequence() == Seq &&
                (ClipboardForeground(Surface) || FinishingCopy);
        };
        if (Current.LastSyncedClipboardHash == Meta.Hash || !MayApply())
        {
            co_await Current.Wire->Write(Kind::ClipboardAck, Bytes{0}, runtime::WireWait);
            co_return;
        }
        co_await Current.Wire->Write(Kind::ClipboardAck, Bytes{1}, runtime::WireWait);
        const bool Applied = co_await ReceiveRichClipboard(*Current.Wire, Meta,
            ClipboardStagingRoot(), false, Options.ClipboardOwner, runtime::WireWait, MayApply);
        if (Applied)
        {
            Current.CopyUntil = {};
            Current.LastClipboardSeq = ClipboardSequence();
            Current.LastSyncedClipboardHash = Meta.Hash;
            Current.Info.ClipboardResult = ClipboardResult::Success;
            ++Current.Info.ClipboardRevision;
            Update();
        }
    }

    auto DesktopService::State::ExchangeClipboard(runtime::Session& Current,
        runtime::ClipboardRequest Request)
        -> asio::awaitable<void>
    {
        auto Result = Request.Outgoing.Result;
        if (Result == ClipboardResult::Success)
        {
            co_await Current.Wire->Write(
                Request.ReadRemote ? Kind::ClipboardRead : Kind::ClipboardWrite,
                std::move(Request.Outgoing.Text), runtime::WireWait);
            const auto Reply = co_await Current.Wire->Read(runtime::WireWait);
            if (Current.Stopped)
            {
                co_return;
            }
            if (Request.SyncRevision &&
                (!Current.Info.ClipboardSync || Request.SyncRevision != Current.SyncRevision))
            {
                co_return;
            }
            if (Reply.Kind != Kind::ClipboardReply || Reply.Body.empty() ||
                Reply.Body.front() > static_cast<std::uint8_t>(ClipboardResult::Unavailable))
            {
                throw ProtocolError("invalid clipboard response");
            }
            Result = static_cast<ClipboardResult>(Reply.Body.front());
            const auto Content = std::span(Reply.Body).subspan(1);
            if (Request.ReadRemote && Result == ClipboardResult::Success)
            {
                if (!ValidClipboardText(Content))
                {
                    throw ProtocolError("invalid clipboard response text");
                }
                if (Request.SyncRevision)
                {
                    if ((Current.ObservedRemote || Clock::now() < Current.CopyUntil) &&
                        (!Current.ObservedRemote || !std::ranges::equal(*Current.ObservedRemote, Content)) &&
                        ClipboardForeground(Request.Surface) &&
                        InspectTextClipboard() == Request.LocalAtRequest &&
                        WriteClipboard(Content, true) == ClipboardResult::Success)
                    {
                        Current.ObservedLocal = Bytes(Content.begin(), Content.end());
                        Current.CopyUntil = {};
                    }
                    Current.ObservedRemote = Bytes(Content.begin(), Content.end());
                }
                else
                {
                    Result = Options.TestWriteClipboard || InputDesktopIsDefault()
                        ? WriteClipboard(Content)
                        : ClipboardResult::Unavailable;
                }
            }
            else if (!Content.empty())
            {
                throw ProtocolError("unexpected clipboard response text");
            }
        }
        if (Request.SyncRevision)
        {
            if (Result == ClipboardResult::Empty && Request.ReadRemote)
            {
                Current.ObservedRemote = Bytes{};
            }
            if (Result == ClipboardResult::Denied)
            {
                StopClipboardSync(Current);
                Current.Info.ClipboardResult = Result;
                ++Current.Info.ClipboardRevision;
                Update();
            }
            co_return;
        }
        Current.Info.ClipboardPending = false;
        Current.Info.ClipboardResult = Result;
        ++Current.Info.ClipboardRevision;
        Update();
    }
} // namespace lr::windows
