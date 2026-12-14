#include <LanRemote/Platform/Windows/ReceiverPipe.hpp>
#include <LanRemote/Platform/Windows/InstalledReceiver.hpp>

#include <windows.h>
#include <aclapi.h>
#include <sddl.h>

#include <algorithm>
#include <array>
#include <exception>
#include <memory>

namespace lr::windows
{
    namespace
    {
        using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
        constexpr DWORD PipeTimeoutMs = 1500;
        constexpr DWORD MaxRequestBytes = 8 * 1024;
        constexpr DWORD MaxResponseBytes = 48 * 1024;
        constexpr DWORD ClientAccess = FILE_READ_DATA | FILE_WRITE_DATA | FILE_READ_ATTRIBUTES |
            FILE_WRITE_ATTRIBUTES | READ_CONTROL | SYNCHRONIZE;
        static_assert(ClientAccess == 0x00120183);

        auto Transfer(HANDLE Pipe, HANDLE Stop, OVERLAPPED& Operation, BOOL Complete, DWORD& Count)
            -> bool
        {
            if (Complete)
            {
                return true;
            }
            if (GetLastError() != ERROR_IO_PENDING)
            {
                return false;
            }
            const std::array Signals{Operation.hEvent, Stop};
            const DWORD Size = Stop ? 2 : 1;
            if (WaitForMultipleObjects(Size, Signals.data(), FALSE, PipeTimeoutMs) == WAIT_OBJECT_0)
            {
                return GetOverlappedResult(Pipe, &Operation, &Count, FALSE) != FALSE;
            }
            CancelIoEx(Pipe, &Operation);
            GetOverlappedResult(Pipe, &Operation, &Count, TRUE);
            return false;
        }

        auto ReadPacket(HANDLE Pipe, HANDLE Stop, DWORD MaxBytes) -> std::optional<std::string>
        {
            const Handle Event(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
            if (!Event)
            {
                return {};
            }
            OVERLAPPED Operation{};
            Operation.hEvent = Event.get();
            std::string Packet(MaxBytes, '\0');
            DWORD Count = 0;
            const BOOL Complete = ReadFile(Pipe, Packet.data(), MaxBytes, &Count, &Operation);
            if (!Transfer(Pipe, Stop, Operation, Complete, Count) || !Count)
            {
                return {};
            }
            Packet.resize(Count);
            return Packet;
        }

        auto WritePacket(HANDLE Pipe, HANDLE Stop, std::string_view Packet) -> bool
        {
            const Handle Event(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
            if (!Event)
            {
                return false;
            }
            OVERLAPPED Operation{};
            Operation.hEvent = Event.get();
            DWORD Count = 0;
            const BOOL Complete = WriteFile(Pipe, Packet.data(), static_cast<DWORD>(Packet.size()), &Count,
                &Operation);
            return Transfer(Pipe, Stop, Operation, Complete, Count) && Count == Packet.size();
        }

        auto MemberOf(HANDLE Token, WELL_KNOWN_SID_TYPE Type) -> bool
        {
            std::array<BYTE, SECURITY_MAX_SID_SIZE> Group{};
            DWORD Size = static_cast<DWORD>(Group.size());
            BOOL Member = FALSE;
            return CreateWellKnownSid(Type, nullptr, Group.data(), &Size) &&
                CheckTokenMembership(Token, Group.data(), &Member) && Member;
        }

        auto OwnsReceiver(HANDLE Token) -> bool
        {
            wchar_t OwnerName[192]{};
            DWORD Size = sizeof(OwnerName);
            if (RegGetValueW(HKEY_LOCAL_MACHINE, ReceiverRegistryKey, ReceiverOwnerValue, RRF_RT_REG_SZ,
                    nullptr, OwnerName, &Size) != ERROR_SUCCESS)
            {
                return false;
            }
            PSID Raw = nullptr;
            if (!ConvertStringSidToSidW(OwnerName, &Raw))
            {
                return false;
            }
            const std::unique_ptr<void, decltype(&LocalFree)> Owner(Raw, LocalFree);
            alignas(TOKEN_USER) std::array<BYTE, sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE> User{};
            return GetTokenInformation(Token, TokenUser, User.data(), static_cast<DWORD>(User.size()),
                       &Size) && EqualSid(Owner.get(), reinterpret_cast<const TOKEN_USER*>(User.data())->User.Sid);
        }

        auto IdentifyCaller(HANDLE Pipe) -> std::optional<ReceiverCaller>
        {
            const auto Console = WTSGetActiveConsoleSessionId();
            ULONG Session = 0;
            if (!Console || Console == DWORD(-1) || !GetNamedPipeClientSessionId(Pipe, &Session) ||
                Session != Console || !ImpersonateNamedPipeClient(Pipe))
            {
                return {};
            }
            HANDLE RawToken = nullptr;
            const BOOL Opened = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &RawToken);
            if (!RevertToSelf())
            {
                // 继续处理将把服务端操作落在不受信任的客户端令牌下。
                TerminateProcess(GetCurrentProcess(), ERROR_CANNOT_IMPERSONATE);
                std::terminate();
            }
            const Handle Token(RawToken, CloseHandle);
            DWORD TokenSession = 0, Bytes = 0;
            if (!Opened || !GetTokenInformation(Token.get(), TokenSessionId, &TokenSession,
                    sizeof(TokenSession), &Bytes) || TokenSession != Session ||
                !MemberOf(Token.get(), WinInteractiveSid))
            {
                return {};
            }
            TOKEN_ELEVATION Elevation{};
            if (GetTokenInformation(Token.get(), TokenElevation, &Elevation, sizeof(Elevation), &Bytes) &&
                Elevation.TokenIsElevated && MemberOf(Token.get(), WinBuiltinAdministratorsSid))
            {
                return ReceiverCaller::ConsoleAdministrator;
            }
            if (OwnsReceiver(Token.get()))
            {
                return ReceiverCaller::ConsoleOwner;
            }
            return ReceiverCaller::ConsoleUser;
        }

        auto SystemOwnsPipe(HANDLE Pipe) -> bool
        {
            PSID Owner = nullptr;
            PSECURITY_DESCRIPTOR Raw = nullptr;
            const auto Status = GetSecurityInfo(Pipe, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION,
                &Owner, nullptr, nullptr, nullptr, &Raw);
            const std::unique_ptr<void, decltype(&LocalFree)> Descriptor(Raw, LocalFree);
            return Status == ERROR_SUCCESS && Owner && IsWellKnownSid(Owner, WinLocalSystemSid);
        }

        auto Accept(HANDLE Pipe, HANDLE Stop) -> bool
        {
            const Handle Event(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
            if (!Event)
            {
                return false;
            }
            OVERLAPPED Operation{};
            Operation.hEvent = Event.get();
            const BOOL Connected = ConnectNamedPipe(Pipe, &Operation);
            if (Connected || GetLastError() == ERROR_PIPE_CONNECTED || GetLastError() == ERROR_NO_DATA)
            {
                return true;
            }
            if (GetLastError() != ERROR_IO_PENDING)
            {
                return false;
            }
            const std::array Signals{Stop, Event.get()};
            DWORD Count = 0;
            if (WaitForMultipleObjects(static_cast<DWORD>(Signals.size()), Signals.data(), FALSE,
                    INFINITE) == WAIT_OBJECT_0 + 1)
            {
                return GetOverlappedResult(Pipe, &Operation, &Count, FALSE) != FALSE ||
                    GetLastError() == ERROR_NO_DATA || GetLastError() == ERROR_BROKEN_PIPE;
            }
            CancelIoEx(Pipe, &Operation);
            GetOverlappedResult(Pipe, &Operation, &Count, TRUE);
            return false;
        }
    }

    auto ServeReceiverPipe(void* StopHandle, const ReceiverRequest& Dispatch) -> std::uint32_t
    {
        const auto Stop = static_cast<HANDLE>(StopHandle);
        PSECURITY_DESCRIPTOR Raw = nullptr;
        // 客户端掩码排除 FILE_CREATE_PIPE_INSTANCE。
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"O:SYG:SYD:P(A;;GA;;;SY)(A;;0x00120183;;;IU)", SDDL_REVISION_1, &Raw, nullptr))
        {
            return GetLastError();
        }
        const std::unique_ptr<void, decltype(&LocalFree)> Descriptor(Raw, LocalFree);
        SECURITY_ATTRIBUTES Security{sizeof(Security), Raw, FALSE};
        const HANDLE RawPipe = CreateNamedPipeW(ReceiverPipeName,
            PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS, 1, MaxResponseBytes,
            MaxRequestBytes, PipeTimeoutMs, &Security);
        if (RawPipe == INVALID_HANDLE_VALUE)
        {
            return GetLastError();
        }
        const Handle Pipe(RawPipe, CloseHandle);
        while (WaitForSingleObject(Stop, 0) == WAIT_TIMEOUT && Accept(Pipe.get(), Stop))
        {
            const auto Request = ReadPacket(Pipe.get(), Stop, MaxRequestBytes);
            const auto Caller = Request ? IdentifyCaller(Pipe.get()) : std::nullopt;
            if (Request && Caller && WaitForSingleObject(Stop, 0) == WAIT_TIMEOUT)
            {
                std::string Reply;
                try
                {
                    Reply = Dispatch(*Caller, *Request);
                }
                catch (const std::exception&)
                {
                    Reply = "ERR request-failed";
                }
                if (Reply.empty() || Reply.size() > MaxResponseBytes)
                {
                    Reply = "ERR response-size";
                }
                if (WritePacket(Pipe.get(), Stop, Reply))
                {
                    // 客户端收到回复后发送 ACK，再回收实例，避免断开时丢弃未读取的数据。
                    (void)ReadPacket(Pipe.get(), Stop, 1);
                }
            }
            DisconnectNamedPipe(Pipe.get());
        }
        return WaitForSingleObject(Stop, 0) == WAIT_OBJECT_0 ? ERROR_SUCCESS : ERROR_PIPE_NOT_CONNECTED;
    }

    auto CallReceiverPipe(std::string_view Request) -> std::optional<std::string>
    {
        if (Request.empty() || Request.size() > MaxRequestBytes)
        {
            return {};
        }
        const auto Open = []
        {
            return CreateFileW(ReceiverPipeName, ClientAccess, 0, nullptr, OPEN_EXISTING,
                FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        };
        const ULONGLONG Deadline = GetTickCount64() + PipeTimeoutMs;
        auto Raw = Open();
        while (Raw == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY)
        {
            const ULONGLONG Now = GetTickCount64();
            if (Now >= Deadline)
            {
                break;
            }
            const DWORD Remaining = static_cast<DWORD>(std::min<ULONGLONG>(Deadline - Now, 250));
            if (!WaitNamedPipeW(ReceiverPipeName, Remaining))
            {
                const DWORD WaitErr = GetLastError();
                if (WaitErr != ERROR_SEM_TIMEOUT && WaitErr != ERROR_PIPE_BUSY)
                {
                    break;
                }
            }
            Raw = Open();
        }
        if (Raw == INVALID_HANDLE_VALUE)
        {
            return {};
        }
        const Handle Pipe(Raw, CloseHandle);
        DWORD Mode = PIPE_READMODE_MESSAGE;
        if (!SystemOwnsPipe(Pipe.get()) || !SetNamedPipeHandleState(Pipe.get(), &Mode, nullptr, nullptr) ||
            !WritePacket(Pipe.get(), nullptr, Request))
        {
            return {};
        }
        auto Reply = ReadPacket(Pipe.get(), nullptr, MaxResponseBytes);
        if (Reply)
        {
            (void)WritePacket(Pipe.get(), nullptr, ".");
        }
        return Reply;
    }
}
