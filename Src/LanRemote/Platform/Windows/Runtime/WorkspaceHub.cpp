#include "Runtime/State.hpp"

#include <LanRemote/Platform/Windows/Desktop.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace lr::windows
{
    auto DesktopService::State::OpenWorkspaceHub(const std::shared_ptr<HubLink>& Link, IPv4 Local,
        bool RequestTurnPort)
        -> asio::awaitable<void>
    {
        if (!UsingHub())
        {
            throw ProtocolError("self-hosted service is disabled");
        }
        co_await Link->Open(HubInterface(Local), HubAddress(), *Options.Internet.HubCertificate,
            runtime::WireWait, OutboundProxy(), HubProtocol::Workspace, RequestTurnPort);
    }

    auto DesktopService::State::OpenWorkspaceTunnel(const std::shared_ptr<ControlChannel>& Wire,
        std::string Command, Digest PeerFp, std::optional<Digest> Ticket)
        -> asio::awaitable<Digest>
    {
        const bool IsAssistance = std::string_view(Command).starts_with("REQUEST ");
        auto Link = std::make_shared<HubLink>(Io.get_executor(), Client);
        Wire->AttachHub(Link);
        co_await OpenWorkspaceHub(Link);
        co_await Link->Write(std::move(Command), runtime::WireWait);
        const auto Response = co_await Link->Read(
            Ticket ? runtime::SetupWait : runtime::ConfirmWait + runtime::SetupWait);
        if (IsAssistance && (Response == "ERR denied" || Response == "ERR timeout"))
        {
            throw ProtocolError("assistance key or request rejected");
        }
        co_return DecodeHubRoute(Response, PeerFp, Ticket);
    }

    auto DesktopService::State::JoinWorkspace(std::shared_ptr<ControlChannel> Wire,
        runtime::HubInvitation Invite)
        -> asio::awaitable<void>
    {
        try
        {
            const bool File = Invite.Purpose == "file";
            co_await OpenWorkspaceTunnel(Wire,
                std::string(File ? "JOINFILE " : "JOIN ") + Invite.Ticket, Invite.Peer,
                Unhex(Invite.Ticket));
            if (ListenInterface && Invite.Generation == HubGeneration && Wire->Open())
            {
                co_await Inbound(Wire, ListenInterface->Address, HubAddress().Ip, false, true,
                    std::move(Invite));
                co_return;
            }
        }
        catch (const std::exception&)
        {
        }
        Wire->Close();
        std::erase(Incoming, Wire);
    }

    auto DesktopService::State::ApproveWorkspace(const std::shared_ptr<HubLink>& Link,
        const runtime::HubInvitation& Invite)
        -> asio::awaitable<bool>
    {
        if (PendingConfirmation || Active || PairingClient || !ListenInterface ||
            (!Options.TestPattern && !UserDesktopActive()))
        {
            co_return false;
        }
        PendingConfirmation = Confirmation{++ConfirmationSequence, false,
            {Invite.Peer, Invite.Name, HubAddress()}, Invite.Origin};
        Decision.reset();
        Update();
        const auto Deadline = Clock::now() + std::chrono::seconds(25);
        while (Invite.Generation == HubGeneration && Link->Socket().is_open() && !Decision &&
            !Closing && Clock::now() < Deadline)
        {
            co_await runtime::Pause(std::chrono::milliseconds(40));
        }
        const bool Allow = Invite.Generation == HubGeneration && Link->Socket().is_open() &&
            Decision.value_or(false) && !Closing && !Active && !PairingClient && ListenInterface;
        PendingConfirmation.reset();
        Decision.reset();
        Update();
        co_return Allow;
    }

    auto DesktopService::State::ReceiveWorkspace(std::shared_ptr<HubLink> Link,
        std::uint64_t Generation, std::string Command, bool IsAssistance)
        -> asio::awaitable<void>
    {
        auto& Receiver = IsAssistance ? AssistanceReceiver : AccountReceiver;
        const auto Current = [&]
        {
            return Receiver == Link && Generation == HubGeneration && !Closing;
        };
        try
        {
            co_await OpenWorkspaceHub(Link);
            co_await Link->Write(std::move(Command), runtime::WireWait);
            const auto Initial = co_await Link->Read(runtime::WireWait);
            if (!Current())
            {
                co_return;
            }
            if (IsAssistance)
            {
                if (Initial.starts_with("ERR "))
                {
                    CheckHubReply(Initial, "OFFER");
                }
                const auto Fields = HubFields(Initial);
                if (Fields.size() != 3 || Fields[0] != "OFFER")
                {
                    throw ProtocolError("invalid assistance offer");
                }
                const auto Key = Unhex(Fields[1]);
                unsigned Seconds{};
                const auto Parsed = std::from_chars(
                    Fields[2].data(), Fields[2].data() + Fields[2].size(), Seconds);
                if (!Key || Parsed.ec != std::errc{} ||
                    Parsed.ptr != Fields[2].data() + Fields[2].size() || !Seconds || Seconds > 3600)
                {
                    throw ProtocolError("invalid assistance offer");
                }
                Assistance.Key = Key;
                Assistance.Until = Clock::now() + std::chrono::seconds(Seconds);
                Assistance.Enabled = true;
                Assistance.Busy = false;
            }
            else
            {
                CheckHubReply(Initial, "READY");
                Account.Online = true;
            }
            Update();
            while (Current())
            {
                const auto Frame = co_await Link->Read(std::chrono::seconds(65));
                if (!Current())
                {
                    break;
                }
                if (Frame == "PING")
                {
                    co_await Link->Write("PONG", runtime::WireWait);
                    continue;
                }
                if (Frame.starts_with("ERR "))
                {
                    CheckHubReply(Frame, "READY");
                }
                const auto Fields = HubFields(Frame);
                if (Fields.size() != 4)
                {
                    throw ProtocolError("invalid account service invitation");
                }
                if (Fields[0] == "FILE" && !IsAssistance)
                {
                    const auto Parent = Unhex(Fields[1]);
                    const auto File = Unhex(Fields[2]);
                    const auto PeerFp = Unhex(Fields[3]);
                    if (Parent && File && PeerFp && Active && Active->Ready &&
                        Active->Info.Hosting && Active->HubTicket == Parent &&
                        Active->Peer == *PeerFp && Active->Files && !Active->Files->Running() &&
                        Incoming.size() < 6)
                    {
                        auto Wire = std::make_shared<ControlChannel>(Io.get_executor(), Server, true);
                        Incoming.push_back(Wire);
                        asio::co_spawn(Io,
                            JoinWorkspace(Wire,
                                {*PeerFp, Fields[2], "file", Generation, Parent,
                                    ConnectionOrigin::Account, {}}),
                            asio::detached);
                    }
                    continue;
                }
                const auto Ticket = Unhex(Fields[1]);
                const auto PeerFp = Unhex(Fields[2]);
                if (Fields[0] != "IN" || Fields[3] != (IsAssistance ? "support" : "account") ||
                    !Ticket || !PeerFp || *PeerFp == DeviceIdentity.Fingerprint)
                {
                    throw ProtocolError("invalid account service invitation");
                }
                const auto Device =
                    std::ranges::find(Account.Devices, *PeerFp, &AccountDevice::Fingerprint);
                const auto Origin =
                    IsAssistance ? ConnectionOrigin::Assistance : ConnectionOrigin::Account;
                auto PeerName = IsAssistance ? std::string("协助者 ") + Fields[2].substr(0, 12)
                    : Device != Account.Devices.end()
                    ? Device->Name
                    : std::string("账号设备 ") + Fields[2].substr(0, 12);
                runtime::HubInvitation Invite{*PeerFp, Fields[1], "control", Generation, Ticket,
                    Origin, std::move(PeerName)};
                const bool SameAccountAutoApprove = !IsAssistance &&
                    Origin == ConnectionOrigin::Account && !PendingConfirmation && !Active &&
                    !PairingClient && ListenInterface &&
                    (Options.TestPattern || Options.SecureDesktop || UserDesktopActive());
                const bool Allowed = Incoming.size() < 6 &&
                    (SameAccountAutoApprove || (IsAssistance && co_await ApproveWorkspace(Link, Invite)));
                if (!Current())
                {
                    break;
                }
                co_await Link->Write(
                    std::string(Allowed ? "APPROVE " : "SKIP ") + Invite.Ticket, runtime::WireWait);
                std::string Reply;
                do
                {
                    Reply = co_await Link->Read(runtime::WireWait);
                    if (Reply == "PING")
                    {
                        co_await Link->Write("PONG", runtime::WireWait);
                    }
                } while (Reply == "PING" && Current());
                if (!Current())
                {
                    break;
                }
                if (Reply == "ERR denied")
                {
                    continue;
                }
                CheckHubReply(
                    Reply, std::string(Allowed ? "APPROVED " : "SKIPPED ") + Invite.Ticket);
                if (!Allowed)
                {
                    continue;
                }
                if (IsAssistance && !Assistance.Fixed)
                {
                    Assistance.Key.reset();
                    Update();
                }
                Invite.ApprovedReceiver = Link;
                Invite.LocalApproval = true;
                auto Wire = std::make_shared<ControlChannel>(Io.get_executor(), Server, true);
                Incoming.push_back(Wire);
                asio::co_spawn(Io, JoinWorkspace(Wire, std::move(Invite)), asio::detached);
            }
        }
        catch (const std::exception& Error)
        {
            if (Current())
            {
                if (IsAssistance)
                {
                    Assistance.Status = Error.what();
                }
                else
                {
                    Account.Status = Error.what();
                }
            }
        }
        Link->Close();
        if (!Current())
        {
            co_return;
        }
        Receiver.reset();
        if (IsAssistance)
        {
            Assistance.Enabled = Assistance.Busy = false;
            Assistance.Key.reset();
        }
        else
        {
            Account.Online = false;
        }
        Update();
    }

    auto DesktopService::State::StartAccountReceiver()
        -> void
    {
        if (!UsingHub() || !ListenInterface || !AccountAuth || AccountReceiver)
        {
            return;
        }
        AccountReceiver = std::make_shared<HubLink>(Io.get_executor(), Client);
        asio::co_spawn(Io,
            ReceiveWorkspace(AccountReceiver, HubGeneration, "LISTEN " + Hex(AccountAuth->Access),
                false),
            asio::detached);
    }

    auto DesktopService::State::EndAssistance()
        -> void
    {
        if (AssistanceReceiver)
        {
            AssistanceReceiver->Close();
        }
        AssistanceReceiver.reset();
        Assistance = {};
        if (Active && Active->Info.Hosting && Active->Info.Origin == ConnectionOrigin::Assistance)
        {
            CloseSession();
        }
    }
} // namespace lr::windows
