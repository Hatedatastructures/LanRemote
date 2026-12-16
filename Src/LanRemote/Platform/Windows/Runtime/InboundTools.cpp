#include "Runtime/State.hpp"

#include <LanRemote/Core/Capabilities.hpp>
#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Platform/Windows/Display.hpp>
#include <LanRemote/Terminal/Terminal.hpp>

#include <algorithm>
#include <chrono>
#include <optional>
#include <span>
#include <string>
#include <utility>

namespace lr::windows
{
    auto DesktopService::State::HandleInboundToolRequest(const std::shared_ptr<ControlChannel>& Wire,
        const Digest& Fingerprint, const Message& First, bool LanAccountAuthorized,
        const std::function<bool()>& LinkAllowed)
        -> asio::awaitable<bool>
    {
        if ((First.Body.empty() || (First.Body.size() == 1 && First.Body[0] == 2)) &&
            First.Kind == Kind::ToolCapabilities)
        {
            const bool Shell = !Options.ManagedReceiver && terminal::Terminal::Available();
            const bool Clipboard = !Options.ManagedReceiver && HasClipboard();
            const std::uint8_t LegacyMask = static_cast<std::uint8_t>(
                (Options.FileTransfer && !Options.ManagedReceiver ? 1 : 0) | (Shell ? 2 : 0) |
                4 | (Clipboard ? 16 : 0));
            Bytes Capabilities{LegacyMask};
            if (!First.Body.empty())
            {
                using Cap = CapabilityFlag;
                CapabilityFlag Extended = Cap::DesktopControl | Cap::ViewOnly |
                    Cap::MultiDisplay | Cap::PrivacyScreen | Cap::WakeOnLan | Cap::Gamepad |
                    Cap::GameLibrary | Cap::PreviewWall | Cap::DevPreview;
                if (Options.FileTransfer && !Options.ManagedReceiver)
                {
                    Extended = Extended | Cap::Files | Cap::FileResume;
                }
                if (Shell)
                {
                    Extended = Extended | Cap::Terminal | Cap::TerminalSpectator;
                }
                if (Clipboard)
                {
                    Extended = Extended | Cap::RichClipboard;
                }
                if (Options.AllowVirtualDisplay)
                {
                    Extended = Extended | Cap::VirtualDisplay;
                }
                const auto Bits = static_cast<std::uint64_t>(Extended);
                for (int Shift = 56; Shift >= 0; Shift -= 8)
                {
                    Capabilities.push_back(static_cast<std::uint8_t>((Bits >> Shift) & 0xffu));
                }
            }
            co_await Wire->Write(
                Kind::ToolCapabilitiesReply, std::move(Capabilities), runtime::WireWait);
            co_return true;
        }
        if (First.Kind == Kind::TerminalList && First.Body.empty())
        {
            const bool Authorized = Trust.Find(Fingerprint) != nullptr || LanAccountAuthorized;
            if (!Authorized || Options.ManagedReceiver)
            {
                co_await Reject(Wire, Rejection::Untrusted);
            }
            else
            {
                co_await Wire->Write(Kind::TerminalListReply,
                    terminal::EncodeTerminalInventory(Terminals.Inventory()), runtime::WireWait);
            }
            co_return true;
        }
        if (First.Kind == Kind::PreviewSnapshotReq &&
            (First.Body.empty() || (First.Body.size() == 1 && First.Body[0] == 1)))
        {
            const bool Authorized = Trust.Find(Fingerprint) != nullptr || LanAccountAuthorized;
            const bool WallpaperOnly = First.Body.size() == 1 && First.Body[0] == 1;
            if (!Authorized || (!WallpaperOnly && Options.ManagedReceiver))
            {
                co_await Reject(Wire, Rejection::Untrusted);
            }
            else
            {
                const auto Frame = WallpaperOnly
                    ? Preview_.CaptureWallpaper()
                    : Preview_.Capture(Privacy_.State().BlankDisplayActive, UserDesktopActive());
                co_await Wire->Write(Kind::PreviewSnapshotData,
                    Frame ? EncodePreviewFrame(*Frame) : Bytes{}, runtime::WireWait);
            }
            co_return true;
        }
        if (First.Kind == Kind::HostInfoReq && First.Body.empty())
        {
            const bool Authorized = Trust.Find(Fingerprint) != nullptr || LanAccountAuthorized;
            if (!Authorized)
            {
                co_await Reject(Wire, Rejection::Untrusted);
            }
            else
            {
                const std::optional<IPv4> ActiveIp = ListenInterface
                    ? std::optional<IPv4>(ListenInterface->Address)
                    : std::nullopt;
                const auto VirtualStatus = Active && Active->Display.IsVirtual
                    ? DisplayStatus::Available
                    : Options.TestPattern ? DisplayStatus::Denied : ProbeVirtualDisplay();
                co_await Wire->Write(Kind::HostInfoReply, runtime::CollectHostSpecsJson(ActiveIp, VirtualStatus),
                    runtime::WireWait);
            }
            co_return true;
        }
        if (First.Kind == Kind::GameLibraryReq && First.Body.empty())
        {
            const bool Authorized = Trust.Find(Fingerprint) != nullptr || LanAccountAuthorized;
            if (!Authorized || Options.ManagedReceiver)
            {
                co_await Reject(Wire, Rejection::Untrusted);
            }
            else
            {
                Games_.RefreshInstalled();
                co_await Wire->Write(
                    Kind::GameLibraryReply, Games_.EncodeReply(), runtime::WireWait);
            }
            co_return true;
        }
        if (First.Kind == Kind::DevPreviewOpen && First.Body.size() >= 4)
        {
            const bool Authorized = Trust.Find(Fingerprint) != nullptr || LanAccountAuthorized;
            if (!Authorized || Options.ManagedReceiver)
            {
                co_await Reject(Wire, Rejection::Untrusted);
            }
            else
            {
                const auto Port = static_cast<std::uint16_t>(
                    (static_cast<std::uint16_t>(First.Body[0]) << 8) | First.Body[1]);
                const auto TtlSec = static_cast<std::uint16_t>(
                    (static_cast<std::uint16_t>(First.Body[2]) << 8) | First.Body[3]);
                const auto LabelBytes = std::min<std::size_t>(First.Body.size() - 4, 128);
                const std::string Label(
                    First.Body.begin() + 4, First.Body.begin() + 4 + LabelBytes);
                const auto Now = std::chrono::steady_clock::now();
                const auto Lease = DevPreview_.OpenLease(
                    Hex(Fingerprint), Label, Port, std::chrono::seconds(TtlSec), Now);
                if (!Lease)
                {
                    co_await Reject(Wire, Rejection::Unavailable);
                }
                else
                {
                    co_await Wire->Write(
                        Kind::DevPreviewData, EncodeDevPreviewReply(*Lease, Now), runtime::WireWait);
                }
            }
            co_return true;
        }
        if (First.Kind == Kind::DevPreviewClose)
        {
            const bool Authorized = Trust.Find(Fingerprint) != nullptr || LanAccountAuthorized;
            if (Authorized)
            {
                const std::string LeaseId(First.Body.begin(), First.Body.end());
                if (LeaseId.empty())
                {
                    DevPreview_.RevokePeer(Hex(Fingerprint));
                }
                else
                {
                    DevPreview_.RevokeLease(LeaseId);
                }
            }
            co_await Wire->Write(Kind::DevPreviewClose, {}, runtime::WireWait);
            co_return true;
        }
        if (First.Body.empty() && First.Kind == Kind::OpenFiles)
        {
            co_await HostFiles(Wire, Fingerprint, LanAccountAuthorized);
            co_return true;
        }
        if (First.Kind == Kind::ToolRequest && !First.Body.empty())
        {
            const auto* Saved = Trust.Find(Fingerprint);
            const bool Authorized = Saved != nullptr || LanAccountAuthorized;
            const bool Read = First.Body.front() == 1;
            const auto Text = std::span<const std::uint8_t>(First.Body).subspan(1);
            if (!Authorized || Options.ManagedReceiver || !HasClipboard() ||
                !InputDesktopIsDefault() ||
                (Read ? !Text.empty() : First.Body.front() != 2 || !ValidClipboardText(Text)))
            {
                co_await Reject(Wire, Rejection::Unavailable);
            }
            else
            {
                // 剪贴板强制默认双向自动同步，无需逐次审批弹窗，且支持在活跃远控会话中随时同步。
                ClipboardContent Value{ClipboardResult::Unavailable, {}};
                if (LinkAllowed() && InputDesktopIsDefault())
                {
                    if (Read)
                    {
                        Value = ReadClipboard();
                    }
                    else
                    {
                        Value.Result = WriteClipboard(Text);
                    }
                }
                Value.Text.insert(Value.Text.begin(), static_cast<std::uint8_t>(Value.Result));
                co_await Wire->Write(
                    Kind::ClipboardReply, std::move(Value.Text), runtime::WireWait);
            }
            co_return true;
        }
        if (First.Kind == Kind::OpenTerminal || First.Kind == Kind::OpenProjectTerminal)
        {
            const auto* Saved = Trust.Find(Fingerprint);
            const bool Authorized = Saved != nullptr || LanAccountAuthorized;
            const bool SessionCompatible = !Active || Active->Peer == Fingerprint;
            if (Authorized && SessionCompatible && !PairingClient && !Options.ManagedReceiver &&
                terminal::Terminal::Available() && InputDesktopIsDefault())
            {
                const Peer Owner = Saved
                    ? *Saved
                    : Peer{Fingerprint, "Same-Account Device", {}, true, std::nullopt};
                auto Request = terminal::ReadOpenRequest(First);
                const bool Approved = (LanAccountAuthorized || CanSkipPairedConsent(Owner))
                    ? true
                    : co_await Ask(Wire, Owner, false, false, SessionTool::Terminal,
                          Request.DirectoryLabel);
                if (Approved && !PairingClient && LinkAllowed() &&
                    (Trust.Find(Fingerprint) || LanAccountAuthorized) && InputDesktopIsDefault())
                {
                    co_await Terminals.Run(Wire, Owner, std::move(Request));
                }
                else
                {
                    co_await Reject(Wire, Rejection::Declined);
                }
            }
            else
            {
                co_await Reject(Wire, Rejection::Unavailable);
            }
            co_return true;
        }
        co_return false;
    }
} // namespace lr::windows
