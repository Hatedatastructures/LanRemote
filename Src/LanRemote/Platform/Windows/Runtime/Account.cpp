#include "Runtime/State.hpp"

#include <LanRemote/Platform/Windows/Credentials.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lr::windows
{
    auto DesktopService::State::AccountCommand(std::string Command, bool Directory)
        -> asio::awaitable<std::vector<std::string>>
    {
        if (AccountRequest)
        {
            throw ProtocolError("another account operation is in progress");
        }
        auto Link = std::make_shared<HubLink>(Io.get_executor(), Client);
        AccountRequest = Link;

        struct FinishGuard
        {
            DesktopService::State& Owner;
            std::shared_ptr<HubLink> Link;

            ~FinishGuard()
            {
                Link->Close();
                if (Owner.AccountRequest == Link)
                {
                    Owner.AccountRequest.reset();
                }
            }
        } Finish{*this, Link};

        const auto Generation = AccountGeneration;
        co_await OpenWorkspaceHub(Link);
        if (Generation != AccountGeneration || Closing)
        {
            throw ProtocolError("account settings changed");
        }
        co_await Link->Write(std::move(Command), runtime::WireWait);
        std::vector<std::string> Replies;
        const auto Deadline = Clock::now() + runtime::WireWait;
        while (Replies.size() < 33 && Clock::now() < Deadline)
        {
            auto Frame = co_await Link->Read(
                std::chrono::ceil<std::chrono::milliseconds>(Deadline - Clock::now()));
            if (Generation != AccountGeneration || Closing)
            {
                throw ProtocolError("account settings changed");
            }
            Replies.push_back(std::move(Frame));
            if (!Directory || Replies.back() == "END" || Replies.back().starts_with("ERR "))
            {
                co_return Replies;
            }
        }
        throw ProtocolError("invalid account device directory");
    }

    auto DesktopService::State::PersistAccount()
        -> void
    {
        if (!PendingAccountSave_)
        {
            return;
        }
        const auto Directory = DiagnosticPath.parent_path();
        const auto Path = Directory / L"account.bin";
        const auto SignedOut = Directory / L"account-signed-out.bin";
        const bool SigningOut = String(*PendingAccountSave_) == "signed-out";
        const auto Failure = SigningOut ? "account sign-out could not clear the saved token"
                                        : "the latest account credentials could not be saved";
        try
        {
            if (SigningOut)
            {
                try
                {
                    SaveUserSettings(Path, *PendingAccountSave_);
                }
                catch (const std::exception&)
                {
                    // An open account.bin can prevent replacement while the profile is still writable.
                    SaveUserSettings(SignedOut, *PendingAccountSave_);
                }
            }
            else
            {
                SaveUserSettings(Path, *PendingAccountSave_);
                // Publish the new token before making it eligible for restoration.
                std::filesystem::remove(SignedOut);
            }
            PendingAccountSave_.reset();
            if (Account.Status == Failure)
            {
                Account.Status.clear();
                Update();
            }
        }
        catch (const std::exception&)
        {
            Account.Status = Failure;
            Update();
        }
    }

    auto DesktopService::State::AcceptAccount(std::string User, HubAuth Auth)
        -> void
    {
        std::ostringstream Output;
        Output << "LRACCOUNT1 " << HubAddress().Ip.Str() << ' ' << HubAddress().Port << ' '
               << Hex(*Options.Internet.HubCertificate) << ' ' << User << ' ' << Hex(Auth.Refresh);
        PendingAccountSave_ = ToBytes(Output.str());
        AccountAuth = Auth;
        Account.User = std::move(User);
        RestoreAccount = false;
        PersistAccount();
    }

    auto DesktopService::State::SavedAccount() const
        -> std::pair<std::string, std::optional<Digest>>
    {
        const auto Directory = DiagnosticPath.parent_path();
        if (!LoadUserSettings(Directory / L"account-signed-out.bin").empty())
        {
            return {};
        }
        const auto Data = LoadUserSettings(Directory / L"account.bin");
        if (Data.empty() || String(Data) == "signed-out")
        {
            return {};
        }
        const auto Fields = HubFields(String(Data));
        if (Fields.size() != 6 || Fields[0] != "LRACCOUNT1" || !ValidAccountName(Fields[4]))
        {
            throw ProtocolError("the saved account profile is invalid");
        }
        if (Fields[1] != HubAddress().Ip.Str() || Fields[2] != std::to_string(HubAddress().Port) ||
            Unhex(Fields[3]) != Options.Internet.HubCertificate)
        {
            return {};
        }
        const auto Refresh = Unhex(Fields[5]);
        if (!Refresh)
        {
            throw ProtocolError("the saved account profile is invalid");
        }
        return {Fields[4], Refresh};
    }

    auto DesktopService::State::RefreshAccount(std::string User, Digest Refresh,
        std::uint64_t Generation)
        -> asio::awaitable<void>
    {
        auto Replies = co_await AccountCommand("REFRESH-RETRY " + Hex(Refresh));
        if (Generation != AccountGeneration || Closing)
        {
            co_return;
        }
        if (Replies.front() == "ERR protocol" || Replies.front() == "ERR denied")
        {
            Replies = co_await AccountCommand("REFRESH " + Hex(Refresh));
            if (Generation != AccountGeneration || Closing)
            {
                co_return;
            }
        }
        if (Replies.front() == "ERR denied")
        {
            RestoreAccount = false;
        }
        AcceptAccount(std::move(User), DecodeHubAuth(Replies.front()));
    }

    auto DesktopService::State::ReadAccountDirectory(std::uint64_t Generation)
        -> asio::awaitable<void>
    {
        if (!AccountAuth)
        {
            co_return;
        }
        auto Replies = co_await AccountCommand("DIR " + Hex(AccountAuth->Access), true);
        if (Generation != AccountGeneration || Closing)
        {
            co_return;
        }
        CheckHubReply(Replies.back(), "END");
        std::vector<AccountDevice> Devices;
        for (auto It = Replies.begin(); It != Replies.end() - 1; ++It)
        {
            auto Device = DecodeHubDevice(*It);
            if (std::ranges::find(Devices, Device.Fingerprint, &AccountDevice::Fingerprint) !=
                Devices.end())
            {
                throw ProtocolError("duplicate account device identity");
            }
            Devices.push_back(std::move(Device));
        }
        Account.Devices = std::move(Devices);
    }

    auto DesktopService::State::MaintainAccount()
        -> asio::awaitable<void>
    {
        while (!Closing)
        {
            const auto Generation = AccountGeneration;
            PersistAccount();
            if (UsingHub() && !Account.Busy && !AccountRequest)
            {
                try
                {
                    if (RestoreAccount && !PendingAccountSave_)
                    {
                        const auto [User, Refresh] = SavedAccount();
                        if (Refresh)
                        {
                            Account.Busy = true;
                            Update();
                            co_await RefreshAccount(User, *Refresh, Generation);
                            if (Generation != AccountGeneration || Closing)
                            {
                                continue;
                            }
                            Account.Busy = false;
                        }
                        else
                        {
                            RestoreAccount = false;
                            Account.Status.clear();
                            Update();
                        }
                    }
                    if (AccountAuth && Clock::now() >= AccountAuth->RenewAt)
                    {
                        co_await RefreshAccount(Account.User, AccountAuth->Refresh, Generation);
                        if (Generation != AccountGeneration || Closing)
                        {
                            continue;
                        }
                    }
                    if (AccountAuth)
                    {
                        StartAccountReceiver();
                        co_await ReadAccountDirectory(Generation);
                        if (Generation != AccountGeneration || Closing)
                        {
                            continue;
                        }
                        if (!PendingAccountSave_)
                        {
                            Account.Status.clear();
                        }
                        Update();
                    }
                }
                catch (const std::exception& Error)
                {
                    if (Generation == AccountGeneration && !Closing)
                    {
                        Account.Busy = false;
                        Account.Status = Error.what();
                        for (auto& Device : Account.Devices)
                        {
                            Device.Online = false;
                        }
                        Update();
                    }
                }
            }
            if (Closing || Generation != AccountGeneration)
            {
                continue;
            }
            const bool Retrying =
                PendingAccountSave_ || (UsingHub() && (AccountAuth || RestoreAccount));
            AccountTimer.expires_after(
                Retrying ? std::chrono::seconds(8) : std::chrono::seconds(60));
            boost::system::error_code Ignored;
            co_await AccountTimer.async_wait(asio::redirect_error(asio::use_awaitable, Ignored));
        }
    }

    auto DesktopService::State::ChangeAccount(std::uint64_t Generation, std::string User,
        std::string Command, std::optional<Digest> Remove, std::optional<Digest> LanSecret)
        -> asio::awaitable<void>
    {
        while (AccountRequest && Generation == AccountGeneration && !Closing)
        {
            co_await runtime::Pause(std::chrono::milliseconds(20));
        }
        if (Generation != AccountGeneration || Closing)
        {
            co_return;
        }
        const bool SigningIn = !User.empty();
        try
        {
            if (SigningIn)
            {
                auto Replies = co_await AccountCommand(std::move(Command));
                const auto Auth = DecodeHubAuth(Replies.front());
                auto Label = Name;
                if (Label.size() > 48)
                {
                    std::size_t End = 48;
                    while (End && (static_cast<unsigned char>(Label[End]) & 0xc0u) == 0x80u)
                    {
                        --End;
                    }
                    Label.resize(End);
                    Label = CleanName(Label);
                }
                auto Bound =
                    co_await AccountCommand("BIND " + Hex(Auth.Access) + ' ' + WireHex(Label));
                CheckHubReply(Bound.front(), "OK");
                if (Generation != AccountGeneration || Closing)
                {
                    co_return;
                }
                Account.Status.clear();
                Account.Devices.clear();
                if (LanSecret)
                {
                    ApplyAccountLanCredentials(User, *LanSecret);
                }
                AcceptAccount(std::move(User), Auth);
            }
            else if (!Command.empty())
            {
                const auto Reply = co_await AccountCommand(std::move(Command));
                CheckHubReply(Reply.front(), "OK");
            }
        }
        catch (const std::exception& Error)
        {
            if (Generation == AccountGeneration)
            {
                Account.Status = Error.what();
            }
        }
        if (Generation != AccountGeneration || Closing)
        {
            co_return;
        }
        if (Remove && *Remove == DeviceIdentity.Fingerprint && Account.Status.empty())
        {
            ClearAccount();
        }
        else if (Remove && Account.Status.empty())
        {
            std::erase_if(Account.Devices,
                [&](const auto& Device) { return Device.Fingerprint == *Remove; });
            if (Active && Active->Info.Origin == ConnectionOrigin::Account &&
                Active->Peer == *Remove)
            {
                CloseSession();
            }
        }
        Account.Busy = false;
        Update();
        AccountTimer.cancel();
    }

    auto DesktopService::State::LoadAccountLanCache()
        -> void
    {
        try
        {
            const auto Data = LoadUserSettings(DiagnosticPath.parent_path() / L"account-lan.bin");
            if (Data.empty() || String(Data) == "signed-out")
            {
                return;
            }
            const auto Fields = HubFields(String(Data));
            if (Fields.size() != 3 || Fields[0] != "LRLANACCT1" || !ValidAccountName(Fields[1]))
            {
                return;
            }
            const auto Secret = Unhex(Fields[2]);
            if (!Secret)
            {
                return;
            }
            {
                std::scoped_lock AccountGuard(AccountLanMutex_);
                AccountLanUser_ = Fields[1];
                AccountLanSecret_ = *Secret;
            }
            if (Account.User.empty())
            {
                Account.User = Fields[1];
            }
            Account.LanTag = runtime::DeriveAccountLanTag(*Secret);
            if (!UsingHub())
            {
                Account.Online = true;
            }
        }
        catch (const std::exception&)
        {
        }
    }

    auto DesktopService::State::SaveAccountLanCache(std::string_view User,
        std::optional<Digest> Secret)
        -> void
    {
        try
        {
            const auto Path = DiagnosticPath.parent_path() / L"account-lan.bin";
            if (!Secret || User.empty())
            {
                SaveUserSettings(Path, ToBytes("signed-out"));
            }
            else
            {
                SaveUserSettings(
                    Path, ToBytes("LRLANACCT1 " + std::string(User) + ' ' + Hex(*Secret)));
            }
        }
        catch (const std::exception&)
        {
        }
    }

    auto DesktopService::State::ApplyAccountLanCredentials(std::string User,
        std::optional<Digest> Secret)
        -> void
    {
        {
            std::scoped_lock AccountGuard(AccountLanMutex_);
            AccountLanUser_ = Secret ? User : std::string{};
            AccountLanSecret_ = Secret;
        }
        SaveAccountLanCache(User, Secret);
        if (Secret)
        {
            Account.User = std::move(User);
            Account.LanTag = runtime::DeriveAccountLanTag(*Secret);
            if (!UsingHub())
            {
                Account.Online = true;
            }
        }
        else
        {
            Account.LanTag.reset();
            if (!AccountAuth)
            {
                Account.User.clear();
                Account.Online = false;
            }
        }
    }

    auto DesktopService::State::IsCachedAccountPeer(const Digest& PeerFp) const
        -> bool
    {
        return std::ranges::find(Account.Devices, PeerFp, &AccountDevice::Fingerprint) !=
            Account.Devices.end();
    }

    auto DesktopService::State::ClearAccount()
        -> void
    {
        RestoreAccount = false;
        AccountAuth.reset();
        {
            std::scoped_lock AccountGuard(AccountLanMutex_);
            AccountLanUser_.clear();
            AccountLanSecret_.reset();
        }
        SaveAccountLanCache({}, std::nullopt);
        Account.User.clear();
        Account.LanTag.reset();
        Account.Devices.clear();
        if (AccountReceiver)
        {
            AccountReceiver->Close();
            AccountReceiver.reset();
        }
        Account.Online = false;
        if (Active && Active->Info.Origin == ConnectionOrigin::Account)
        {
            CloseSession();
        }
        PendingAccountSave_ = ToBytes("signed-out");
        PersistAccount();
    }
} // namespace lr::windows
