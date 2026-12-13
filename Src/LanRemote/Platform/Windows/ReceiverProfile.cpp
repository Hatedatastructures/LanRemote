#include <LanRemote/Platform/Windows/Detail/ReceiverProfile.hpp>

#include <LanRemote/Platform/Windows/Credentials.hpp>
#include <LanRemote/Platform/Windows/Network.hpp>
#include <LanRemote/Platform/Windows/Detail/ReceiverInterface.hpp>

#include <windows.h>
#include <aclapi.h>
#include <objbase.h>
#include <sddl.h>

#include <array>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <system_error>

namespace lr::windows
{
    namespace
    {
        constexpr std::array Files{L"identity.bin", L"trust.bin", L"internet.bin",
            L"receiver-interface.bin"};

        auto AdministrativeSid(PSID Sid) -> bool
        {
            return Sid && (IsWellKnownSid(Sid, WinLocalSystemSid) ||
                IsWellKnownSid(Sid, WinBuiltinAdministratorsSid));
        }

        auto ListedPath(const std::filesystem::path& Path) -> bool
        {
            if (GetFileAttributesW(Path.c_str()) != INVALID_FILE_ATTRIBUTES)
            {
                return true;
            }
            const auto Error = GetLastError();
            if (Error != ERROR_FILE_NOT_FOUND && Error != ERROR_PATH_NOT_FOUND)
            {
                throw std::system_error(static_cast<int>(Error), std::system_category(),
                    "checking receiver profile path");
            }
            return false;
        }

        auto CheckProfilePath(const std::filesystem::path& Path, bool Directory) -> void
        {
            const auto Attributes = GetFileAttributesW(Path.c_str());
            if (Attributes == INVALID_FILE_ATTRIBUTES || (Attributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
                ((Attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != Directory)
            {
                throw std::runtime_error("invalid receiver profile path");
            }
            PSID Owner = nullptr;
            PACL Acl = nullptr;
            PSECURITY_DESCRIPTOR Raw = nullptr;
            const auto Status = GetNamedSecurityInfoW(Path.c_str(), SE_FILE_OBJECT,
                OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &Owner, nullptr, &Acl, nullptr,
                &Raw);
            const std::unique_ptr<void, decltype(&LocalFree)> Descriptor(Raw, LocalFree);
            if (Status != ERROR_SUCCESS || !AdministrativeSid(Owner) || !Acl)
            {
                throw std::runtime_error("unprotected receiver profile");
            }
            for (DWORD Index = 0; Index < Acl->AceCount; ++Index)
            {
                void* RawAce = nullptr;
                if (!GetAce(Acl, Index, &RawAce))
                {
                    throw std::runtime_error("invalid receiver profile ACL");
                }
                const auto& Header = *static_cast<const ACE_HEADER*>(RawAce);
                if (Header.AceType == ACCESS_DENIED_ACE_TYPE)
                {
                    continue;
                }
                if (Header.AceType != ACCESS_ALLOWED_ACE_TYPE ||
                    !AdministrativeSid(&static_cast<ACCESS_ALLOWED_ACE*>(RawAce)->SidStart))
                {
                    throw std::runtime_error("receiver profile grants nonadministrative access");
                }
            }
        }

        auto IsSid(std::wstring_view Name) -> bool
        {
            if (!Name.starts_with(L"S-1-") || Name.size() > 184 ||
                Name.find_first_not_of(L"S-0123456789") != Name.npos)
            {
                return false;
            }
            PSID Raw = nullptr;
            const bool Parsed = ConvertStringSidToSidW(std::wstring(Name).c_str(), &Raw) != FALSE;
            if (Raw)
            {
                LocalFree(Raw);
            }
            return Parsed;
        }

        auto LegacyProfile(const std::filesystem::path& Root)
            -> std::optional<std::filesystem::path>
        {
            const auto Selection = Root / L"migration-source.txt";
            if (ListedPath(Selection))
            {
                CheckProfilePath(Selection, false);
                if (std::filesystem::file_size(Selection) > 186)
                {
                    throw std::runtime_error("invalid receiver migration selection");
                }
                std::ifstream Input(Selection);
                std::string Name;
                if (!(Input >> Name) || !IsSid(Wide(Name)))
                {
                    throw std::runtime_error("invalid receiver migration SID");
                }
                const auto User = Root / Wide(Name);
                CheckProfilePath(User, true);
                CheckProfilePath(User / L"LanRemote", true);
                CheckProfilePath(User / L"LanRemote" / L"identity.bin", false);
                return User / L"LanRemote";
            }
            std::optional<std::filesystem::path> Legacy;
            for (const auto& Entry : std::filesystem::directory_iterator(Root))
            {
                if (!IsSid(Entry.path().filename().native()))
                {
                    continue;
                }
                CheckProfilePath(Entry.path(), true);
                const auto Candidate = Entry.path() / L"LanRemote";
                if (!ListedPath(Candidate))
                {
                    continue;
                }
                CheckProfilePath(Candidate, true);
                if (!ListedPath(Candidate / L"identity.bin"))
                {
                    continue;
                }
                if (Legacy)
                {
                    throw std::runtime_error("multiple legacy receiver identities require selection");
                }
                Legacy = Candidate;
            }
            return Legacy;
        }

        auto ValidateProfile(const std::filesystem::path& Profile) -> void
        {
            CheckProfilePath(Profile, true);
            for (const auto* Name : Files)
            {
                if (ListedPath(Profile / Name))
                {
                    CheckProfilePath(Profile / Name, false);
                }
            }
            CheckProfilePath(Profile / L"identity.bin", false);
            (void)IdentityStore(Profile).LoadOrCreate("LanRemote Device");
            (void)TrustStore(Profile / L"trust.bin").Load();
            (void)LoadInternet(Profile / L"internet.bin");
            (void)ReceiverInterfacePreference::Decode(String(LoadUserSettings(Profile / L"receiver-interface.bin")));
        }

        auto CopyProfile(const std::filesystem::path& From, const std::filesystem::path& To) -> void
        {
            for (const auto* Name : Files)
            {
                const auto Source = From / Name;
                if (ListedPath(Source))
                {
                    CheckProfilePath(Source, false);
                    if (std::filesystem::file_size(Source) > 512 * 1024)
                    {
                        throw std::runtime_error("receiver migration asset is too large");
                    }
                    std::filesystem::copy_file(Source, To / Name);
                }
            }

            // 旧 Direct 仅授权普通桌面，迁移后由本机管理员重新授权。
            const TrustStore Store(To / L"trust.bin");
            auto Peers = Store.Load();
            for (auto& Peer : Peers)
            {
                Peer.Direct = false;
            }
            if (!Peers.empty())
            {
                Store.Save(Peers);
            }
        }
    }

    auto PrepareReceiverProfile(const std::filesystem::path& Root) -> std::filesystem::path
    {
        CheckProfilePath(Root, true);
        const auto Machine = Root / L"Machine";
        if (ListedPath(Machine))
        {
            ValidateProfile(Machine);
            return Machine;
        }
        const auto Legacy = LegacyProfile(Root);
        GUID Id{};
        wchar_t Name[40]{};
        if (FAILED(CoCreateGuid(&Id)) || !StringFromGUID2(Id, Name, static_cast<int>(std::size(Name))))
        {
            throw std::runtime_error("cannot allocate receiver migration directory");
        }
        const auto Stage = Root / (std::wstring(L".machine-") + Name);
        if (!CreateDirectoryW(Stage.c_str(), nullptr))
        {
            throw std::runtime_error("cannot create receiver migration directory");
        }
        try
        {
            CheckProfilePath(Stage, true);
            if (Legacy)
            {
                CopyProfile(*Legacy, Stage);
            }
            else
            {
                (void)IdentityStore(Stage).LoadOrCreate("LanRemote Device");
            }
            ValidateProfile(Stage);
            if (!MoveFileExW(Stage.c_str(), Machine.c_str(), MOVEFILE_WRITE_THROUGH))
            {
                throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                    "publishing machine receiver identity");
            }
        }
        catch (...)
        {
            for (const auto* File : Files)
            {
                DeleteFileW((Stage / File).c_str());
            }
            RemoveDirectoryW(Stage.c_str());
            throw;
        }
        return Machine;
    }
}
