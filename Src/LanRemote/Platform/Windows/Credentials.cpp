#include <LanRemote/Platform/Windows/Credentials.hpp>

#include <windows.h>
#include <objbase.h>
#include <wincrypt.h>

#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <system_error>

namespace lr
{
    namespace
    {
        constexpr DWORD MaxIdentityFieldBytes = 128 * 1024;
        constexpr DWORD MaxIdentityFileBytes = 13 + 2 * MaxIdentityFieldBytes;
        // Device preferences allow 36 KiB of plaintext. Leave room for the DPAPI envelope.
        constexpr DWORD MaxSettingsFileBytes = 64 * 1024;

        void FailIf(bool Failed, const char* Message)
        {
            if (Failed)
                throw std::runtime_error(Message);
        }

        std::vector<std::uint8_t> Protect(std::span<const std::uint8_t> Input)
        {
            BYTE Empty = 0;
            DATA_BLOB Source{static_cast<DWORD>(Input.size()),
                Input.empty() ? &Empty : const_cast<BYTE*>(Input.data())};
            DATA_BLOB Result{};
            FailIf(!CryptProtectData(&Source, L"LanRemote identity", nullptr, nullptr, nullptr,
                       CRYPTPROTECT_UI_FORBIDDEN, &Result),
                "CryptProtectData failed");
            const std::unique_ptr<void, decltype(&LocalFree)> Buffer(Result.pbData, LocalFree);
            return {Result.pbData, Result.pbData + Result.cbData};
        }

        std::vector<std::uint8_t> Unprotect(std::span<const std::uint8_t> Input)
        {
            DATA_BLOB Source{static_cast<DWORD>(Input.size()), const_cast<BYTE*>(Input.data())};
            DATA_BLOB Result{};
            FailIf(!CryptUnprotectData(&Source, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN,
                       &Result),
                "CryptUnprotectData failed");
            const std::unique_ptr<void, decltype(&LocalFree)> Buffer(Result.pbData, LocalFree);
            if (!Result.cbData)
            {
                return {};
            }
            return {Result.pbData, Result.pbData + Result.cbData};
        }

        auto FileError(DWORD Error, const char* Operation) -> std::system_error
        {
            return std::system_error(static_cast<int>(Error), std::system_category(), Operation);
        }

        auto ReadStoredFile(const std::filesystem::path& Path, DWORD MaxBytes) -> std::optional<Bytes>
        {
            const auto Handle = CreateFileW(Path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (Handle == INVALID_HANDLE_VALUE)
            {
                const auto Error = GetLastError();
                if (Error == ERROR_FILE_NOT_FOUND || Error == ERROR_PATH_NOT_FOUND)
                {
                    return std::nullopt;
                }
                throw FileError(Error, "cannot open credential file");
            }
            const std::unique_ptr<void, decltype(&CloseHandle)> File(Handle, CloseHandle);
            BY_HANDLE_FILE_INFORMATION Info{};
            if (!GetFileInformationByHandle(File.get(), &Info))
            {
                throw FileError(GetLastError(), "cannot inspect credential file");
            }
            if (Info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
            {
                throw std::runtime_error("invalid credential file type");
            }
            if (!Info.nFileSizeHigh && !Info.nFileSizeLow)
            {
                throw std::runtime_error("empty credential file");
            }
            if (Info.nFileSizeHigh || Info.nFileSizeLow > MaxBytes)
            {
                throw std::runtime_error("credential file is too large");
            }
            Bytes Data(Info.nFileSizeLow);
            DWORD Read = 0;
            if (!ReadFile(File.get(), Data.data(), Info.nFileSizeLow, &Read, nullptr))
            {
                throw FileError(GetLastError(), "cannot read credential file");
            }
            if (Read != Info.nFileSizeLow)
            {
                throw FileError(ERROR_HANDLE_EOF, "incomplete credential file read");
            }
            return Data;
        }

        void WriteStoredFile(const std::filesystem::path& Path, std::span<const std::uint8_t> Data,
            DWORD MoveFlags)
        {
            auto Temporary = Path;
            GUID Id{};
            if (FAILED(CoCreateGuid(&Id)))
            {
                throw std::runtime_error("cannot allocate temporary credential filename");
            }
            wchar_t Suffix[39]{};
            if (!StringFromGUID2(Id, Suffix, static_cast<int>(std::size(Suffix))))
            {
                throw std::runtime_error("cannot format temporary credential filename");
            }
            Temporary += Suffix;
            Temporary += L".new";
            try
            {
                std::ofstream File(Temporary, std::ios::binary | std::ios::trunc);
                File.write(reinterpret_cast<const char*>(Data.data()),
                    static_cast<std::streamsize>(Data.size()));
                File.close();
                if (!File)
                {
                    throw std::runtime_error("cannot write credential file");
                }
                if (!MoveFileExW(Temporary.c_str(), Path.c_str(), MoveFlags | MOVEFILE_WRITE_THROUGH))
                {
                    throw FileError(GetLastError(), "cannot publish credential file");
                }
            }
            catch (...)
            {
                std::error_code Ignored;
                std::filesystem::remove(Temporary, Ignored);
                throw;
            }
        }

        void Put32(Bytes& Data, std::uint32_t Value)
        {
            Data.push_back(static_cast<std::uint8_t>(Value >> 24));
            Data.push_back(static_cast<std::uint8_t>(Value >> 16));
            Data.push_back(static_cast<std::uint8_t>(Value >> 8));
            Data.push_back(static_cast<std::uint8_t>(Value));
        }

        std::uint32_t Get32(std::span<const std::uint8_t>& Data)
        {
            if (Data.size() < 4)
                throw std::runtime_error("truncated identity file");
            const auto Value = std::uint32_t(Data[0]) << 24 | std::uint32_t(Data[1]) << 16 |
                std::uint32_t(Data[2]) << 8 | Data[3];
            Data = Data.subspan(4);
            return Value;
        }

        auto DecodeIdentity(std::span<const std::uint8_t> Input) -> Identity
        {
            if (Input.size() < 13 || String(Input.first(5)) != "LRID1")
            {
                throw std::runtime_error("invalid identity file");
            }
            Input = Input.subspan(5);
            const auto CertificateSize = Get32(Input);
            const auto EncryptedKeySize = Get32(Input);
            if (!CertificateSize || !EncryptedKeySize || CertificateSize > MaxIdentityFieldBytes ||
                EncryptedKeySize > MaxIdentityFieldBytes || Input.size() != CertificateSize + EncryptedKeySize)
            {
                throw std::runtime_error("invalid identity sizes");
            }
            return RestoreIdentity(String(Input.first(CertificateSize)),
                String(Unprotect(Input.subspan(CertificateSize))));
        }

    } // namespace

    IdentityStore::IdentityStore(std::filesystem::path Directory) : Directory(std::move(Directory))
    {
    }

    Identity IdentityStore::LoadOrCreate(std::string_view DeviceName)
    {
        std::filesystem::create_directories(Directory);
        const auto Path = Directory / "identity.bin";
        if (const auto Stored = ReadStoredFile(Path, MaxIdentityFileBytes))
        {
            DeviceIdentity = DecodeIdentity(*Stored);
            return DeviceIdentity;
        }

        auto Created = CreateIdentity(DeviceName);
        const auto ProtectedKey =
            Protect(std::span(reinterpret_cast<const std::uint8_t*>(Created.PrivateKeyPem.data()),
                Created.PrivateKeyPem.size()));
        Bytes Data{'L', 'R', 'I', 'D', '1'};
        Put32(Data, static_cast<std::uint32_t>(Created.CertificatePem.size()));
        Put32(Data, static_cast<std::uint32_t>(ProtectedKey.size()));
        Data.insert(Data.end(), Created.CertificatePem.begin(), Created.CertificatePem.end());
        Data.insert(Data.end(), ProtectedKey.begin(), ProtectedKey.end());
        try
        {
            WriteStoredFile(Path, Data, 0);
        }
        catch (const std::system_error& Error)
        {
            if (Error.code().value() != ERROR_ALREADY_EXISTS && Error.code().value() != ERROR_FILE_EXISTS)
            {
                throw;
            }
            // Concurrent first use can publish an identity before this process moves its temporary file.
            if (const auto Winner = ReadStoredFile(Path, MaxIdentityFileBytes))
            {
                DeviceIdentity = DecodeIdentity(*Winner);
                return DeviceIdentity;
            }
            throw;
        }
        DeviceIdentity = std::move(Created);
        return DeviceIdentity;
    }

    TrustStore::TrustStore(std::filesystem::path File) : File(std::move(File))
    {
    }

    std::vector<Peer> TrustStore::Load() const
    {
        auto Plaintext = LoadUserSettings(File);
        if (Plaintext.empty())
            return {};
        return DecodePeers(Plaintext);
    }

    void TrustStore::Save(std::span<const Peer> Peers) const
    {
        const auto Plaintext = EncodePeers(Peers);
        SaveUserSettings(File, Plaintext);
    }

    Bytes LoadUserSettings(const std::filesystem::path& Path)
    {
        const auto Stored = ReadStoredFile(Path, MaxSettingsFileBytes);
        return Stored ? Unprotect(*Stored) : Bytes{};
    }

    void SaveUserSettings(const std::filesystem::path& Path, std::span<const std::uint8_t> Plain)
    {
        if (Plain.size() > MaxSettingsFileBytes)
        {
            throw std::runtime_error("credential settings are too large");
        }
        const auto Protected = Protect(Plain);
        if (Protected.size() > MaxSettingsFileBytes)
        {
            throw std::runtime_error("encrypted credential settings are too large");
        }
        if (!Path.parent_path().empty())
            std::filesystem::create_directories(Path.parent_path());
        WriteStoredFile(Path, Protected, MOVEFILE_REPLACE_EXISTING);
    }

} // namespace lr
