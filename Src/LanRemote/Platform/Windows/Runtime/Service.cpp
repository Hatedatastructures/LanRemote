#include <LanRemote/Platform/Windows/Runtime.hpp>
#include "Runtime/State.hpp"

#include <LanRemote/Platform/Windows/Desktop.hpp>

#include <openssl/rand.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace lr::windows
{
    DesktopService::State::State(std::filesystem::path Directory, std::string DeviceName,
        DesktopOptions Config)
        : Options(std::move(Config)), Lock(runtime::LockStore(Directory)),
          Name(CleanName(DeviceName)),
          DeviceIdentity(Options.MachineIdentity
              ? *Options.MachineIdentity
              : IdentityStore(Directory).LoadOrCreate("LanRemote Device")),
          Store(Directory / "trust.bin"),
          Trust(Options.MachineIdentity ? std::move(Options.MachinePeers) : Store.Load()),
          Server(DeviceIdentity, true), Client(DeviceIdentity, false),
          DiagnosticPath(Directory / "diagnostics.log"), KeepAlive(asio::make_work_guard(Io))
    {
        ValidateInternet(Options.Internet, Options.TestInternet);
        LoadAccountLanCache();
        if (!Trust.Peers().empty())
        {
            PrepareVideo(false);
        }
        Update();
        asio::co_spawn(Io, MaintainAccount(), asio::detached);
        asio::co_spawn(Io, MaintainPairOffers(), asio::detached);
        Worker = std::thread([this] { Io.run(); });
    }

    auto DesktopService::State::Update()
        -> void
    {
        DesktopState Latest;
        Latest.Accepting = ListenInterface.has_value();
        Latest.LanListening = static_cast<bool>(Listener);
        Latest.HubOnline = HubOnline;
        Latest.HubStatus = HubStatus;
        Latest.Network = ListenInterface;
        Latest.Pairing = Code;
        Latest.ShortPairingCode = ShortPairingCode;
        Latest.PublishingShortPairingCode = PairOffer && ShortPairingCode.empty();
        Latest.PairUntil = PairUntil;
        Latest.PairingPermanent = (PairUntil == Clock::time_point::max()) &&
            (Code.has_value() || !ShortPairingCode.empty());
        Latest.PairingReusable = Tokens.Reusable();
        Latest.Confirmation = PendingConfirmation;
        Latest.Terminals = Terminals.Inventory();
        Latest.Peers = Trust.Peers();
        Latest.Account = Account;
        Latest.Assistance = Assistance;
        Latest.UnattendedAccessEnabled = UnattendedAccessEnabled_;
        Latest.SecureDesktopEnabled = Options.SecureDesktop;
        Latest.TrustedLanDirectEnabled = TrustedLanDirectEnabled_;
        Latest.AccessPasswordEnabled = AccessPasswordSet_;
        Latest.AccessLocked = AccessLocked_;
        if (Active)
        {
            Latest.Session = Active->Info;
            if (Active->Files)
            {
                Latest.Session.File = Active->Files->Progress();
            }
        }
        Latest.Status = Status;
        Latest.Adding = PairingClient && !PairingCancelled;
        Latest.StatusCode = runtime::StatusCategory(Status);
        if (Latest.Adding || Status == "paired")
        {
            Latest.PairedDevice = PairedDevice;
        }
        LogState(Latest);
        bool ResumePreload = false;
        {
            std::scoped_lock Guard(ViewMutex);
            ResumePreload = runtime::DeferHardwarePreload(View.Session) &&
                !runtime::DeferHardwarePreload(Latest.Session);
            View = std::move(Latest);
        }
        if (ResumePreload)
        {
            VideoReady.notify_all();
        }
        if (Options.StateChanged)
        {
            Options.StateChanged();
        }
    }

    auto DesktopService::State::Post(std::function<void()> Task)
        -> void
    {
        asio::post(Io,
            [this, Task = std::move(Task)]
            {
                if (Closing)
                {
                    return;
                }
                try
                {
                    Task();
                }
                catch (const std::exception& Error)
                {
                    Status = Error.what();
                    Update();
                }
            });
    }

    auto DesktopService::State::Commit(TrustRegistry Next)
        -> void
    {
        if (!Options.MachineIdentity)
        {
            Store.Save(Next.Peers());
        }
        Trust = std::move(Next);
    }

    auto DesktopService::State::Remember(Peer PeerInfo)
        -> void
    {
        auto Next = Trust;
        if (const auto* Existing = Next.Find(PeerInfo.Fingerprint))
        {
            PeerInfo.Direct = Existing->Direct;
            Next.Revoke(PeerInfo.Fingerprint);
        }
        if (Options.MachineIdentity &&
            (!Options.StoreMachinePeer || !Options.StoreMachinePeer(PeerInfo)))
        {
            throw std::runtime_error("machine receiver could not save the paired device");
        }
        Next.Add(std::move(PeerInfo));
        Commit(std::move(Next));
    }

    auto DesktopService::State::SetPhase(const std::shared_ptr<runtime::Session>& Current,
        Phase Next)
        -> void
    {
        if (Current->Stopped)
        {
            throw std::runtime_error("session cancelled");
        }
        if (!Current->Machine.Transition(Next))
        {
            throw std::logic_error("invalid session transition");
        }
        Current->Info.Phase = Next;
        Update();
    }

    auto DesktopService::State::CloseDirectListener()
        -> void
    {
        if (Listener)
        {
            boost::system::error_code Ignored;
            Listener->close(Ignored);
            Listener.reset();
        }
    }

    auto DesktopService::State::StopListening()
        -> void
    {
        Terminals.Clear();
        StopHubRegistration();
        ClosePairing();
        CloseDirectListener();
        for (const auto& Channel : Incoming)
        {
            Channel->Close();
        }
        if (Active && Active->Info.Hosting)
        {
            CloseSession();
        }
        MediaResume.reset();
        ListenInterface.reset();
    }

    auto DesktopService::State::PrepareVideo(bool Sending)
        -> void
    {
        auto& Task = Sending ? CapturePreparation : DisplayPreparation;
        if (Task.joinable() || Closing)
        {
            return;
        }
        try
        {
            Task = std::jthread(
                [this, Sending](std::stop_token Stop)
                {
                    try
                    {
                        media::PreloadVideoPlugins(Sending, Stop, [this, Stop]
                        {
                            std::unique_lock Guard(ViewMutex);
                            VideoReady.wait(Guard, Stop,
                                [this] { return !runtime::DeferHardwarePreload(View.Session); });
                        });
                    }
                    catch (const std::exception&)
                    {
                        // Session startup reports any missing backend.
                    }
                });
        }
        catch (const std::system_error&)
        {
            // The session can still load its plugins on demand.
        }
    }

    auto DesktopService::State::Shutdown()
        -> void
    {
        asio::post(Io,
            [this]
            {
                Closing = true;
                if (EnrollmentLink)
                {
                    EnrollmentLink->Close();
                }
                ++AccountGeneration;
                if (AccountRequest)
                {
                    AccountRequest->Close();
                }
                AccountTimer.cancel();
                CapturePreparation.request_stop();
                DisplayPreparation.request_stop();
                StopListening();
                CloseSession();
                if (PairingClient)
                {
                    PairingClient->Close();
                }
                KeepAlive.reset();
            });
        Worker.join();
    }

    DesktopService::DesktopService(std::filesystem::path Directory, std::string Name,
        DesktopOptions Options)
        : Implementation(std::make_unique<State>(
              std::move(Directory), std::move(Name), std::move(Options)))
    {
    }

    DesktopService::~DesktopService()
    {
        Implementation->Shutdown();
    }

    void DesktopService::Listen(std::optional<Interface> Network)
    {
        auto& Owner = *Implementation;
        Owner.Post(
            [&Owner, Network = std::move(Network)]
            {
                Owner.StopListening();
                if (Network)
                {
                    const auto Interfaces = LanInterfaces();
                    const auto Found = std::ranges::find_if(Interfaces,
                        [&](const auto& Device)
                        {
                            return Network->Index == Device.Index &&
                                Network->Address == Device.Address;
                        });
                    if (!Owner.Options.TestInterface && Found == Interfaces.end())
                    {
                        Owner.Update();
                        throw std::runtime_error("the selected LAN interface is unavailable");
                    }
                    const auto Selected = Found == Interfaces.end() ? *Network : *Found;
                    if (!runtime::HubOnlyReceiving(Owner.Options.Internet))
                    {
                        try
                        {
                            Owner.Listener = Owner.Bind(Selected, Owner.Options.Control, false);
                        }
                        catch (const std::exception&)
                        {
                            std::this_thread::sleep_for(std::chrono::milliseconds(120));
                            try
                            {
                                Owner.Listener = Owner.Bind(Selected, Owner.Options.Control, false);
                            }
                            catch (const std::exception&)
                            {
                                Owner.Status =
                                    "端口 45861 被另一个 LanRemote 进程占用，请关闭重复窗口或后台服务后重试。";
                                Owner.Update();
                                return;
                            }
                        }
                    }
                    Owner.ListenInterface = Selected;
                    Owner.PrepareVideo(true);
                    Owner.StartHubRegistration();
                }
                Owner.Status.clear();
                Owner.Update();
            });
    }

    void DesktopService::RefreshHubRegistration()
    {
        Implementation->Post(
            [Owner = Implementation.get()]
            {
                if (Owner->Registration)
                {
                    Owner->RefreshHubRequested_ = true;
                    Owner->Registration->Close();
                }
                else
                {
                    Owner->HubRetry.cancel();
                }
            });
    }

    void DesktopService::ConfigureInternet(InternetSettings Settings)
    {
        ValidateInternet(Settings, Implementation->Options.TestInternet);
        Implementation->Post(
            [Owner = Implementation.get(), Settings = std::move(Settings)]
            {
                const bool HubOnly = runtime::HubOnlyReceiving(Settings);
                bool ListenerFailed = false;
                if (Owner->ListenInterface && !HubOnly && !Owner->Listener)
                {
                    try
                    {
                        Owner->Listener =
                            Owner->Bind(*Owner->ListenInterface, Owner->Options.Control, false);
                    }
                    catch (const std::exception&)
                    {
                        Owner->StopListening();
                        ListenerFailed = true;
                    }
                }
                if (HubOnly)
                {
                    Owner->CloseDirectListener();
                }
                Owner->StopHubRegistration();
                ++Owner->AccountGeneration;
                if (Owner->AccountRequest)
                {
                    Owner->AccountRequest->Close();
                }
                Owner->AccountRequest.reset();
                Owner->AccountAuth.reset();
                if (Owner->AccountLanSecret_ && !Owner->AccountLanUser_.empty())
                {
                    Owner->Account.User = Owner->AccountLanUser_;
                    Owner->Account.Online = false;
                    Owner->Account.Devices.clear();
                    Owner->Account.LanTag =
                        runtime::DeriveAccountLanTag(*Owner->AccountLanSecret_);
                }
                else
                {
                    Owner->Account = {};
                }
                Owner->RestoreAccount = true;
                Owner->Options.Internet = Settings;
                Owner->ClosePairing();
                if (Owner->PairingClient)
                {
                    Owner->PairingCancelled = true;
                    Owner->PairingClient->Close();
                }
                if (Owner->Active && (HubOnly || Owner->Active->Info.Route != MediaRoute::Lan))
                {
                    Owner->CloseSession();
                }
                Owner->StartHubRegistration();
                Owner->AccountTimer.cancel();
                if (ListenerFailed)
                {
                    Owner->Status = "局域网端口不可用，已暂停接收。请检查端口后重新开启。";
                }
                Owner->Update();
            });
    }

    void DesktopService::VerifyRelayEnrollment(InternetSettings Settings,
        std::optional<Digest> Invitation, std::function<void(std::string)> Finished)
    {
        auto* Owner = Implementation.get();
        ValidateInternet(Settings, Owner->Options.TestInternet);
        if (!Settings.Enabled || !Settings.UseHub || !Settings.HubCertificate)
        {
            throw ProtocolError("invalid relay enrollment settings");
        }
        asio::co_spawn(Owner->Io, Owner->VerifyRelay(std::move(Settings), Invitation),
            [Finished = std::move(Finished)](std::exception_ptr Error, std::string Message)
            { Finished(Error ? "中转登记失败，请稍后重试。" : std::move(Message)); });
    }

    void DesktopService::AllowVirtualDisplay(bool Enabled)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Enabled]
            {
                Owner->Options.AllowVirtualDisplay = Enabled;
                if (!Enabled && Owner->Active && Owner->Active->Info.Hosting &&
                    (Owner->Active->Info.Requested.VirtualDisplay ||
                        (Owner->Active->Info.DisplayDevices &&
                            Owner->Active->Info.DisplayDevices->OwnedId)))
                {
                    Owner->CloseSession();
                }
                Owner->Update();
            });
    }

    void DesktopService::AllowScreenModes(bool Enabled)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Enabled]
            {
                Owner->Options.AllowScreenModes = Enabled;
                Owner->Options.AllowScreenScaling = Enabled;
                if (!Enabled && Owner->Active && Owner->Active->Info.Hosting &&
                    Owner->Active->Info.ScreenModeChanged)
                {
                    Owner->CloseSession();
                }
                Owner->Update();
            });
    }

    void DesktopService::SetFileLimit(unsigned Kbps)
    {
        if (Kbps && (Kbps < 32 || Kbps > MaxNetworkKbps))
        {
            throw ProtocolError("invalid file bandwidth limit");
        }
        Implementation->Post(
            [Owner = Implementation.get(), Kbps]
            {
                Owner->Options.FileLimitKbps = Kbps;
                if (Owner->Active)
                {
                    Owner->PaceFiles(*Owner->Active);
                }
            });
    }

    void DesktopService::SetDirect(Digest Peer, bool Allow)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Peer, Allow]
            {
                auto Next = Owner->Trust;
                Next.SetDirect(Peer, Allow);
                Owner->Commit(std::move(Next));
                if (!Allow && Owner->Active && Owner->Active->SecureDesktop &&
                    Owner->Active->Peer == Peer)
                {
                    Owner->CloseSession(true);
                }
                if (!Allow && Owner->MediaResume && Owner->MediaResume->Peer == Peer)
                {
                    Owner->MediaResume.reset();
                }
                Owner->Update();
            });
    }

    void DesktopService::SetUnattendedAccess(bool Enabled)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Enabled]
            {
                if (!Owner->Options.ManagedReceiver)
                {
                    return;
                }
                Owner->UnattendedAccessEnabled_ = Enabled;
                Owner->Update();
            });
    }

    void DesktopService::SetTrustedLanDirect(bool Enabled)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Enabled]
            {
                if (Owner->TrustedLanDirectEnabled_ == Enabled)
                {
                    return;
                }
                Owner->TrustedLanDirectEnabled_ = Enabled;
                Owner->Update();
            });
    }

    void DesktopService::EndTerminal(std::uint64_t Id)
    {
        Implementation->Post([Owner = Implementation.get(), Id] { Owner->Terminals.End(Id); });
    }

    void DesktopService::AllowSecureDesktop(bool Enabled)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Enabled]
            {
                if (Owner->Options.ManagedReceiver)
                {
                    Owner->Options.SecureDesktop = Enabled;
                    if (!Enabled && Owner->Active && Owner->Active->SecureDesktop)
                    {
                        Owner->CloseSession(true);
                    }
                    Owner->Update();
                }
            });
    }

    void DesktopService::Revoke(Digest Peer)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Peer]
            {
                auto Next = Owner->Trust;
                if (!Next.Revoke(Peer))
                {
                    return;
                }
                Owner->Terminals.Revoke(Peer);
                Owner->Preview_.Clear();
                Owner->DevPreview_.RevokePeer(Hex(Peer));
                if (Owner->Active && Owner->Active->Peer == Peer)
                {
                    Owner->CloseSession(true);
                }
                if (Owner->MediaResume && Owner->MediaResume->Peer == Peer)
                {
                    Owner->MediaResume.reset();
                }
                Owner->Commit(std::move(Next));
                Owner->Update();
            });
    }

    void DesktopService::RememberMachinePeer(Peer PeerInfo)
    {
        Implementation->Post(
            [Owner = Implementation.get(), PeerInfo = std::move(PeerInfo)]() mutable
            {
                if (Owner->Options.ManagedReceiver &&
                    PeerInfo.Fingerprint != Owner->DeviceIdentity.Fingerprint)
                {
                    PeerInfo.Direct = false;
                    Owner->Remember(std::move(PeerInfo));
                    Owner->Update();
                }
            });
    }

    void DesktopService::RefreshMachinePeers(std::vector<Peer> Peers)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Peers = std::move(Peers)]() mutable
            {
                if (Owner->Options.MachineIdentity)
                {
                    Owner->Trust = TrustRegistry(std::move(Peers));
                    Owner->Update();
                }
            });
    }

    void DesktopService::AllowSystemAudio(bool Enabled)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Enabled]
            {
                Owner->Options.ShareAudio = Enabled;
                if (!Enabled && Owner->Active && Owner->Active->Info.Hosting &&
                    Owner->Active->Info.AudioShared)
                {
                    Owner->CloseSession();
                }
                Owner->Update();
            });
    }

    void DesktopService::SetAccessPassword(std::string Password)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Password = std::move(Password)]() mutable
            {
                if (Password.empty())
                {
                    Owner->AccessPasswordSet_ = false;
                    Owner->AccessPasswordSalt_.fill(0);
                    Owner->AccessPasswordHash_.fill(0);
                }
                else
                {
                    if (RAND_bytes(Owner->AccessPasswordSalt_.data(),
                            static_cast<int>(Owner->AccessPasswordSalt_.size())) == 1)
                    {
                        Owner->AccessPasswordHash_ = runtime::Sha256Concat(
                            {Owner->AccessPasswordSalt_, runtime::BytesView(Password)});
                        Owner->AccessPasswordSet_ = true;
                    }
                }
                Owner->Update();
            });
    }

    void DesktopService::SetAccessLocked(bool Locked)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Locked]
            {
                Owner->AccessLocked_ = Locked;
                Owner->Update();
            });
    }

    void DesktopService::SetClientAccessPassword(std::string Password)
    {
        Implementation->Post(
            [Owner = Implementation.get(), Password = std::move(Password)]() mutable
            { Owner->ClientAccessPassword_ = std::move(Password); });
    }

    DesktopState DesktopService::Snapshot() const
    {
        std::scoped_lock Guard(Implementation->ViewMutex);
        return Implementation->View;
    }

    auto DesktopService::UnattendedAccessEnabled() const
        -> bool
    {
        std::scoped_lock Guard(Implementation->ViewMutex);
        return Implementation->View.UnattendedAccessEnabled;
    }

    auto DesktopService::TrustedLanDirectEnabled() const
        -> bool
    {
        std::scoped_lock Guard(Implementation->ViewMutex);
        return Implementation->View.TrustedLanDirectEnabled;
    }

    Digest DesktopService::Fingerprint() const
    {
        return Implementation->DeviceIdentity.Fingerprint;
    }
} // namespace lr::windows
