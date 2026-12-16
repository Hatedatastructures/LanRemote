#include <LanRemote/Platform/Windows/Runtime.hpp>
#include "Runtime/State.hpp"

#include <LanRemote/Platform/Windows/Credentials.hpp>
#include <LanRemote/Platform/Windows/Desktop.hpp>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

namespace lr::windows
{
    auto DesktopService::State::CloseSession(bool Revoking)
        -> void
    {
        InputGeneration.store(0, std::memory_order_release);
        {
            std::scoped_lock Guard(InputMutex);
            FastInputActiveSender.reset();
            FastInputActiveGen = 0;
            FastRoute = {};
        }
        MediaResume.reset();
        if (!Active)
        {
            return;
        }
        Active->Revoked = Revoking && Active->Info.Hosting && Active->Ready;
        Active->Stopped = true;
        if (Active->FastInputSend)
        {
            Active->FastInputSend->Close();
            Active->FastInputSend.reset();
        }
        if (Active->FastInputRecv)
        {
            Active->FastInputRecv->Close();
            Active->FastInputRecv.reset();
        }
        if (Active->VoiceMic)
        {
            Active->VoiceMic->Close();
            Active->VoiceMic.reset();
        }
        if (Active->VoiceRouter)
        {
            Active->VoiceRouter->Close();
            Active->VoiceRouter.reset();
        }
        if (Active->PortLease)
        {
            Active->PortLease->Close();
        }
        if (Active->CredentialRequest)
        {
            Active->CredentialRequest->Close();
        }
        if (Active->Permit)
        {
            Active->Permit->Disable();
        }
        StopFiles(*Active);
        // A streaming host replies on its next control read after blocking input.
        const bool NotifyViewer = Active->Info.Hosting && Active->Ready && !Closing;
        if (!NotifyViewer && Active->Wire)
        {
            Active->Wire->Close();
        }
        Active->Machine.Disconnect();
    }

    auto DesktopService::State::StopFiles(runtime::Session& Current)
        -> void
    {
        if (Current.Files)
        {
            Current.Files->Close();
        }
        Current.Files.reset();
        if (Current.FileDial)
        {
            Current.FileDial->Close();
        }
        Current.FileDial.reset();
    }

    auto DesktopService::State::CreateFileLink()
        -> std::shared_ptr<FileLink>
    {
        return std::make_shared<FileLink>([this] { Update(); },
            [TestPattern = Options.TestPattern] { return TestPattern || InputDesktopIsDefault(); });
    }

    void DesktopService::StartPairing(std::chrono::seconds Duration, bool PublicCode,
        PairingFormat Format, bool Reusable)
    {
        auto& Owner = *Implementation;
        Owner.Post(
            [&Owner, Duration, PublicCode, Format, Reusable]
            {
                if (!Owner.ListenInterface)
                {
                    throw std::runtime_error("enable receiving first");
                }
                if (Owner.PendingConfirmation)
                {
                    throw std::runtime_error("a confirmation is already pending");
                }
                const bool Permanent = Reusable && Duration == std::chrono::seconds(0);
                if (!Permanent && Duration <= std::chrono::seconds(0))
                {
                    throw std::runtime_error("invalid pairing duration");
                }
                const bool ViaHub = PublicCode && Owner.UsingHub();
                if (!ViaHub && !Owner.Listener)
                {
                    throw ProtocolError("仅中继模式请生成公网添加码。");
                }
                if (Owner.UsingProxy() && !ViaHub)
                {
                    throw ProtocolError("proxy mode requires a self-hosted pairing code");
                }
                if (ViaHub && !Owner.HubOnline)
                {
                    throw std::runtime_error("self-hosted service registration is offline");
                }
                if (PublicCode && !ViaHub &&
                    (!Owner.Options.Internet.Enabled || !Owner.Options.Internet.Address.Value))
                {
                    throw std::runtime_error("no public IPv4 is configured for the host");
                }
                Owner.ClosePairing();
                constexpr auto MaxFiniteDuration =
                    std::chrono::seconds(std::chrono::hours(24 * 365 * 50));
                const bool EffectivePermanent = Permanent || Duration >= MaxFiniteDuration;
                const auto Deadline =
                    EffectivePermanent ? Clock::time_point::max() : Clock::now() + Duration;
                const auto Token = EffectivePermanent
                    ? runtime::RandomDigest()
                    : DatedPairToken(runtime::RandomDigest(),
                          std::chrono::floor<std::chrono::seconds>(
                              std::chrono::system_clock::now() + Duration));
                if (!ViaHub)
                {
                    Owner.PairListener = Owner.Bind(*Owner.ListenInterface, Owner.Options.Pair, true);
                }
                const auto TargetAddress = ViaHub ? Owner.HubAddress()
                                                  : lr::Address{PublicCode
                                                            ? Owner.Options.Internet.Address
                                                            : Owner.ListenInterface->Address,
                                                        Owner.Options.Pair};
                PairCode Offer{TargetAddress, Owner.DeviceIdentity.Fingerprint, Token,
                    ViaHub ? Owner.Options.Internet.HubCertificate : std::nullopt};
                Owner.ArmPairing(Token, Deadline, Reusable || EffectivePermanent);
                if (ViaHub && Format == PairingFormat::NumericPreferred)
                {
                    Owner.PairOffer = std::make_shared<const PairCode>(std::move(Offer));
                    Owner.PairOfferChanged.cancel();
                    Owner.Status.clear();
                }
                else
                {
                    Owner.Code = std::move(Offer);
                }
                Owner.Update();
            });
    }

    void DesktopService::CancelPairing()
    {
        Implementation->Post(
            [Owner = Implementation.get()]
            {
                Owner->ClosePairing();
                Owner->Update();
            });
    }

    void DesktopService::Pair(PairCode Code)
    {
        Implementation->Post([Owner = Implementation.get(), Code] { Owner->BeginAddPeer(Code); });
    }

    void DesktopService::Pair(std::string NumericCode)
    {
        Implementation->Post(
            [Owner = Implementation.get(), NumericCode = std::move(NumericCode)]() mutable
            {
                if (!ValidHubPairCode(NumericCode))
                {
                    throw ProtocolError("invalid relay pairing code");
                }
                Owner->BeginAddPeer(std::move(NumericCode));
            });
    }

    void DesktopService::CancelPairRequest()
    {
        Implementation->Post(
            [Owner = Implementation.get()]
            {
                if (!Owner->PairingClient)
                {
                    return;
                }
                Owner->PairingCancelled = true;
                Owner->Status = "pairing cancelled";
                Owner->PairingClient->Close();
                Owner->Update();
            });
    }

    void DesktopService::Confirm(std::uint64_t Id, bool Allow)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Id, Allow]
            {
                if (Owner->PendingConfirmation && Owner->PendingConfirmation->Id == Id &&
                    !Owner->Decision)
                {
                    Owner->Decision = Allow;
                }
            });
    }

    void DesktopService::Connect(Digest Peer, Address Address, VideoConfig Quality, void* Window,
        Clock::time_point RequestedAt, QualityPolicy Policy)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Peer, Address, Quality, Window, RequestedAt, Policy]
            {
                if (Owner->Active || Owner->PairingClient)
                {
                    throw std::runtime_error("another operation is in progress");
                }
                const auto* Trusted = Owner->Trust.Find(Peer);
                if (!Trusted)
                {
                    throw std::runtime_error("device must be paired before connection");
                }
                auto Current = std::make_shared<runtime::Session>();
                Current->Clicked = RequestedAt;
                Current->Peer = Peer;
                Current->QualityPolicy = Policy;
                Current->Info.Peer = Trusted->Name;
                Owner->Status.clear();
                Owner->Active = Current;
                asio::co_spawn(
                    Owner->Io, Owner->ViewPeer(Current, Address, Quality, Window), asio::detached);
            });
    }

    void DesktopService::ConnectLanAccount(Digest Peer, Address Address, std::string PeerName,
        VideoConfig Quality, void* Window, Clock::time_point RequestedAt, QualityPolicy Policy)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Peer, Address, PeerName = std::move(PeerName), Quality,
                Window, RequestedAt, Policy]() mutable
            {
                if (Owner->Active || Owner->PairingClient)
                {
                    throw std::runtime_error("another operation is in progress");
                }
                if (Peer == Owner->DeviceIdentity.Fingerprint)
                {
                    throw ProtocolError("请选择另一台设备。");
                }
                if (!Owner->AccountLanSecret_ && !Owner->IsCachedAccountPeer(Peer))
                {
                    throw ProtocolError("请先登录同账号后再直连该局域网设备。");
                }
                auto Current = std::make_shared<runtime::Session>();
                Current->Clicked = RequestedAt;
                Current->Peer = Peer;
                Current->QualityPolicy = Policy;
                Current->Info.Origin = ConnectionOrigin::Account;
                Current->LanAccountAuth = Owner->AccountLanSecret_.has_value();
                Current->Info.Peer = PeerName.empty() ? "同账号设备 " + Hex(Peer).substr(0, 12)
                                                      : CleanName(PeerName);
                Owner->Status.clear();
                Owner->Active = Current;
                Owner->PrepareVideo(false);
                asio::co_spawn(
                    Owner->Io, Owner->ViewPeer(Current, Address, Quality, Window), asio::detached);
            });
    }

    void DesktopService::ConnectTrustedLan(Digest Peer, Address Address, std::string PeerName,
        VideoConfig Quality, void* Window, Clock::time_point RequestedAt, QualityPolicy Policy)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Peer, Address, PeerName = std::move(PeerName), Quality,
                Window, RequestedAt, Policy]() mutable
            {
                if (Owner->Active || Owner->PairingClient)
                {
                    throw std::runtime_error("another operation is in progress");
                }
                if (Peer == Owner->DeviceIdentity.Fingerprint)
                {
                    throw ProtocolError("请选择另一台设备。");
                }
                if (!Address.Ip.IsLocalRange())
                {
                    throw ProtocolError("局域网直连仅支持同网段 IPv4 设备。");
                }
                auto Current = std::make_shared<runtime::Session>();
                Current->Clicked = RequestedAt;
                Current->Peer = Peer;
                Current->QualityPolicy = Policy;
                Current->Info.Origin = ConnectionOrigin::Paired;
                Current->LanAccountAuth = false;
                Current->TrustedLanAuth = true;
                Current->Info.Peer = PeerName.empty() ? "局域网设备 " + Hex(Peer).substr(0, 12)
                                                      : CleanName(PeerName);
                Owner->Status.clear();
                Owner->Active = Current;
                Owner->PrepareVideo(false);
                asio::co_spawn(
                    Owner->Io, Owner->ViewPeer(Current, Address, Quality, Window), asio::detached);
            });
    }

    void DesktopService::Disconnect()
    {
        Implementation->Post(
            [Owner = Implementation.get()]
            {
                Owner->CloseSession();
                Owner->Update();
            });
    }

    void DesktopService::LoginAccount(std::string User, std::string Password,
        std::optional<Digest> Invite)
    {
        if (!ValidAccountName(User) || Password.size() < 6 || Password.size() > 96)
        {
            throw ProtocolError(
                "账号为 3 至 64 位小写字母、数字、点、下划线或连字符。密码需为 6 至 96 个 UTF-8 字节。");
        }
        const auto LanSecret = runtime::DeriveAccountLanSecret(User, Password);
        const auto PasswordBytes = Password.size();
        auto Command = Invite ? "REGISTER " + Hex(*Invite) + ' ' : std::string("LOGIN ");
        Command += User + ' ' + WireHex(Password);
        SecureZeroMemory(Password.data(), Password.size());
        Implementation->Post(
            [Owner = Implementation.get(), User = std::move(User), Command = std::move(Command),
                LanSecret, HasInvite = Invite.has_value(), PasswordBytes]() mutable
            {
                if (Owner->Account.Busy || Owner->AccountAuth)
                {
                    throw ProtocolError("请等当前账号操作结束或先退出已登录账号。");
                }
                if (!Owner->UsingHub())
                {
                    if (HasInvite)
                    {
                        throw ProtocolError("使用邀请码注册需要先配置自建服务。");
                    }
                    Owner->RestoreAccount = false;
                    Owner->Account.Status.clear();
                    Owner->Account.Devices.clear();
                    Owner->ApplyAccountLanCredentials(std::move(User), LanSecret);
                    Owner->Update();
                    return;
                }
                if (PasswordBytes < 12)
                {
                    throw ProtocolError("登录自建服务时，密码需为 12 至 96 个 UTF-8 字节。");
                }
                Owner->RestoreAccount = false;
                Owner->Account.Busy = true;
                Owner->Account.Status.clear();
                Owner->Update();
                asio::co_spawn(Owner->Io,
                    Owner->ChangeAccount(Owner->AccountGeneration, std::move(User),
                        std::move(Command), std::nullopt, LanSecret),
                    asio::detached);
            });
    }

    void DesktopService::LogoutAccount()
    {
        Implementation->Post(
            [Owner = Implementation.get()]
            {
                if (!Owner->AccountAuth && !Owner->RestoreAccount && !Owner->AccountLanSecret_)
                {
                    return;
                }
                std::string Command;
                if (Owner->AccountAuth && Owner->UsingHub())
                {
                    Command = "LOGOUT " + Hex(Owner->AccountAuth->Access);
                }
                ++Owner->AccountGeneration;
                if (Owner->AccountRequest)
                {
                    Owner->AccountRequest->Close();
                    Owner->AccountRequest.reset();
                }
                Owner->Account.Busy = !Command.empty();
                Owner->Account.Status.clear();
                Owner->ClearAccount();
                Owner->Update();
                if (!Command.empty())
                {
                    asio::co_spawn(Owner->Io,
                        Owner->ChangeAccount(Owner->AccountGeneration, {}, std::move(Command)),
                        asio::detached);
                }
            });
    }

    void DesktopService::SetAccountLanCredentials(std::string User, std::optional<Digest> Secret)
    {
        Implementation->Post(
            [Owner = Implementation.get(), User = std::move(User), Secret]() mutable
            {
                if (Secret && !ValidAccountName(User))
                {
                    return;
                }
                Owner->ApplyAccountLanCredentials(std::move(User), Secret);
                Owner->Update();
            });
    }

    auto DesktopService::AccountLanCredentials() const
        -> std::pair<std::string, std::optional<Digest>>
    {
        std::scoped_lock Lock(Implementation->AccountLanMutex_);
        return {Implementation->AccountLanUser_, Implementation->AccountLanSecret_};
    }

    void DesktopService::RemoveAccountDevice(Digest Peer)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Peer]
            {
                if (!Owner->AccountAuth || Owner->Account.Busy)
                {
                    throw ProtocolError("请登录账号后管理设备。");
                }
                Owner->Account.Busy = true;
                Owner->Account.Status.clear();
                Owner->Update();
                asio::co_spawn(Owner->Io,
                    Owner->ChangeAccount(Owner->AccountGeneration, {},
                        "UNBIND " + Hex(Owner->AccountAuth->Access) + ' ' + Hex(Peer), Peer),
                    asio::detached);
            });
    }

    void DesktopService::RefreshAccountDirectory()
    {
        Implementation->Post([Owner = Implementation.get()] { Owner->AccountTimer.cancel(); });
    }

    void DesktopService::StartAssistance(std::optional<Digest> Admission, bool Fixed, bool Rotate)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Admission, Fixed, Rotate]
            {
                if (!Owner->UsingHub() || !Owner->ListenInterface)
                {
                    throw ProtocolError("请先配置自建服务并开启本机接收。");
                }
                if (Owner->Active && Owner->Active->Info.Origin == ConnectionOrigin::Assistance)
                {
                    throw ProtocolError("请先结束当前协助会话。");
                }
                std::optional<Digest> Key;
                if (Fixed)
                {
                    const auto Path = Owner->DiagnosticPath.parent_path() / L"support-key.bin";
                    if (!Rotate)
                    {
                        Key = Unhex(String(LoadUserSettings(Path)));
                    }
                    if (!Key)
                    {
                        Key = runtime::RandomDigest();
                        SaveUserSettings(Path, ToBytes(Hex(*Key)));
                    }
                }
                Owner->EndAssistance();
                auto Command = "RECEIVE " + (Admission ? Hex(*Admission) : std::string("-"));
                if (Key)
                {
                    Command += ' ' + Hex(*Key);
                }
                Owner->Assistance.Busy = true;
                Owner->Assistance.Fixed = Fixed;
                Owner->AssistanceReceiver =
                    std::make_shared<HubLink>(Owner->Io.get_executor(), Owner->Client);
                Owner->Update();
                asio::co_spawn(Owner->Io,
                    Owner->ReceiveWorkspace(Owner->AssistanceReceiver, Owner->HubGeneration,
                        std::move(Command), true),
                    asio::detached);
            });
    }

    void DesktopService::StopAssistance()
    {
        Implementation->Post(
            [Owner = Implementation.get()]
            {
                Owner->EndAssistance();
                Owner->Update();
            });
    }

    void DesktopService::ConnectWorkspace(Digest Peer, VideoConfig Quality, void* Window,
        Clock::time_point RequestedAt, QualityPolicy Policy, std::optional<Digest> AssistanceKey)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Peer, Quality, Window, RequestedAt, Policy, AssistanceKey]
            {
                if (Owner->Active || Owner->PairingClient)
                {
                    throw ProtocolError("another operation is in progress");
                }
                if (!Owner->UsingHub())
                {
                    throw ProtocolError("self-hosted service is disabled");
                }
                if (Peer == Owner->DeviceIdentity.Fingerprint)
                {
                    throw ProtocolError("请选择另一台设备。");
                }
                const auto Device =
                    std::ranges::find(Owner->Account.Devices, Peer, &AccountDevice::Fingerprint);
                if (!AssistanceKey &&
                    (!Owner->AccountAuth || Device == Owner->Account.Devices.end() ||
                        !Device->Online))
                {
                    throw HubUnavailable("the device is offline on the self-hosted service");
                }
                auto Current = std::make_shared<runtime::Session>();
                Current->Clicked = RequestedAt;
                Current->Peer = Peer;
                Current->QualityPolicy = Policy;
                Current->AssistanceKey = AssistanceKey;
                Current->Info.Origin =
                    AssistanceKey ? ConnectionOrigin::Assistance : ConnectionOrigin::Account;
                Current->Info.Peer =
                    AssistanceKey ? "协助连接 " + Hex(Peer).substr(0, 12) : Device->Name;
                Owner->Status.clear();
                Owner->Active = Current;
                Owner->PrepareVideo(false);
                const Address TargetAddress{Owner->HubAddress().Ip, Owner->Options.Control};
                asio::co_spawn(Owner->Io, Owner->ViewPeer(Current, TargetAddress, Quality, Window),
                    asio::detached);
            });
    }
} // namespace lr::windows
