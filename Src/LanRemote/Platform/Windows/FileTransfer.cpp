#include "FileTransfer.hpp"
#include <LanRemote/Platform/Windows/System.hpp>

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <limits>
#include <boost/asio/experimental/awaitable_operators.hpp>

namespace lr::windows
{
    namespace
    {

        using namespace std::chrono_literals;
        using DiskFile = asio::windows::random_access_handle;
        constexpr std::size_t ChunkBytes = 32 * 1024;
        constexpr auto CommandWait = 5s;
        constexpr auto RecipientWait = 75s;
        constexpr auto FileKeepalive = 20s;

        bool Busy(FilePhase Phase)
        {
            return Phase == FilePhase::Queued || Phase == FilePhase::AwaitingPeer ||
                Phase == FilePhase::Incoming || Phase == FilePhase::Sending || Phase == FilePhase::Receiving;
        }

        bool ValidFileName(std::string_view Name)
        {
            const auto Value = Wide(Name);
            return !Value.empty() && Value.size() <= 255 && Value.front() != L' ' && Value.back() != L' ' &&
                Value.back() != L'.' &&
                std::ranges::none_of(Value,
                    [](wchar_t C)
                    {
                        return C < 32 || (C >= 0x7f && C <= 0x9f) || (C >= 0x202a && C <= 0x202e) ||
                            (C >= 0x2066 && C <= 0x2069) ||
                            std::wstring_view(L"<>:\"/\\|?*").find(C) != std::wstring_view::npos;
                    });
        }

        Bytes OfferBody(const FileProgress& Progress)
        {
            Bytes Body;
            for (int Shift = 56; Shift >= 0; Shift -= 8)
                Body.push_back(static_cast<std::uint8_t>(Progress.Total >> Shift));
            Body.insert(Body.end(), Progress.Name.begin(), Progress.Name.end());
            return Body;
        }

        std::pair<std::string, std::uint64_t> ParseOffer(std::span<const std::uint8_t> Body)
        {
            if (Body.size() <= 8 || Body.size() > 8 + 255 * 4)
                throw ProtocolError("invalid file offer length");
            std::uint64_t Size = 0;
            for (const auto Byte : Body.first(8))
                Size = (Size << 8) | Byte;
            auto Name = String(Body.subspan(8));
            if (!ValidFileName(Name) ||
                Size > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()))
            {
                throw ProtocolError("invalid file offer");
            }
            return {std::move(Name), Size};
        }

        struct ResumeOffer
        {
            std::string Name;
            std::uint64_t Size = 0;
            std::uint64_t Offset = 0;
        };

        ResumeOffer ParseResumeOffer(std::span<const std::uint8_t> Body)
        {
            if (Body.size() <= 16 || Body.size() > 16 + 255 * 4)
                throw ProtocolError("invalid file resume offer length");
            std::uint64_t Size = 0;
            for (const auto Byte : Body.first(8))
                Size = (Size << 8) | Byte;
            std::uint64_t Offset = 0;
            for (const auto Byte : Body.subspan(8, 8))
                Offset = (Offset << 8) | Byte;
            auto Name = String(Body.subspan(16));
            if (!ValidFileName(Name) ||
                Size > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()) ||
                Offset > Size)
            {
                throw ProtocolError("invalid file resume offer");
            }
            return {std::move(Name), Size, Offset};
        }

        HANDLE AssignFile(DiskFile& File, const std::filesystem::path& Path, DWORD Access, DWORD Sharing,
            DWORD Disposition)
        {
            const auto Handle = CreateFileW(Path.c_str(), Access, Sharing, nullptr, Disposition,
                FILE_FLAG_OVERLAPPED | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (Handle == INVALID_HANDLE_VALUE)
                throw std::runtime_error("file is inaccessible");
            boost::system::error_code Error;
            File.assign(Handle, Error);
            if (Error)
            {
                CloseHandle(Handle);
                if (Disposition == CREATE_NEW)
                    DeleteFileW(Path.c_str());
                throw boost::system::system_error(Error);
            }
            return Handle;
        }

        struct PartialFile
        {
            explicit PartialFile(asio::any_io_executor Executor, const std::filesystem::path& Destination,
                std::uint64_t ExpectedTotal)
                : Handle(Executor)
            {
                auto Temp = Destination.parent_path() /
                    (std::wstring(L".lanremote-resume-") + Destination.filename().wstring() + L".partial");
                std::error_code Error;
                if (std::filesystem::is_regular_file(Temp, Error))
                {
                    const auto Existing = std::filesystem::file_size(Temp, Error);
                    if (!Error && Existing > 0 && Existing < ExpectedTotal)
                    {
                        AssignFile(Handle, Temp, GENERIC_WRITE, 0, OPEN_EXISTING);
                        ExistingOffset = Existing;
                        Path = std::move(Temp);
                        return;
                    }
                    DeleteFileW(Temp.c_str());
                }
                AssignFile(Handle, Temp, GENERIC_WRITE, 0, CREATE_ALWAYS);
                Path = std::move(Temp);
            }

            ~PartialFile()
            {
                boost::system::error_code Error;
                Handle.close(Error);
                if (DeleteOnAbort && !Path.empty())
                    DeleteFileW(Path.c_str());
            }

            void Commit(const std::filesystem::path& Destination)
            {
                Handle.close();
                if (!MoveFileExW(Path.c_str(), Destination.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                {
                    throw std::runtime_error("could not save received file");
                }
                Path.clear();
            }

            DiskFile Handle;
            std::filesystem::path Path;
            std::uint64_t ExistingOffset = 0;
            bool DeleteOnAbort = false;
        };

    } // namespace

    struct FileLink::State
    {
        State(std::function<void()> Notify, std::function<bool()> DesktopAvailable)
            : Changed(std::move(Notify)), DesktopAvailable(std::move(DesktopAvailable))
        {
        }

        FileProgress Progress;
        std::shared_ptr<ControlChannel> Wire;
        std::unique_ptr<DiskFile> Source;
        Bytes Bitmap;
        DiskFile* Writing = nullptr;
        std::optional<std::filesystem::path> Decision;
        std::optional<asio::steady_timer> IdleTimer, ConsentTimer, PaceTimer;
        bool PeerQueued = false;
        std::function<void()> Changed;
        const std::function<bool()> DesktopAvailable;
        Clock::time_point UpdateAfter{};
        Clock::time_point RateSince{};
        std::uint64_t MeasuredBytes = 0;
        unsigned LimitKbps = 0;
        bool Closed = false;

        bool HasSource() const
        {
            return Source || !Bitmap.empty();
        }

        auto RequireDesktop() const
            -> void
        {
            if (!DesktopAvailable())
            {
                throw std::runtime_error("file transfer requires the user desktop");
            }
        }

        void ClearSource()
        {
            Source.reset();
            Bytes{}.swap(Bitmap);
        }

        void Phase(FilePhase Value)
        {
            Progress.Phase = Value;
            if (Value == FilePhase::Sending || Value == FilePhase::Receiving)
            {
                RateSince = Clock::now();
                MeasuredBytes = Progress.Transferred;
                Progress.Kbps = 0;
            }
            Changed();
        }

        void Advance(std::size_t Count)
        {
            Progress.Transferred += Count;
            const auto Now = Clock::now();
            if (Now - RateSince >= 1s || (!Progress.Kbps && Progress.Transferred == Progress.Total))
            {
                const auto Seconds = std::chrono::duration<double>(Now - RateSince).count();
                if (Seconds > 0)
                    Progress.Kbps = static_cast<unsigned>(std::min<double>(MaxNetworkKbps,
                        static_cast<double>(Progress.Transferred - MeasuredBytes) * 0.008 / Seconds));
                MeasuredBytes = Progress.Transferred;
                RateSince = Now;
            }
            if (Now >= UpdateAfter)
            {
                UpdateAfter = Now + 200ms;
                Changed();
            }
        }

        void Interrupt()
        {
            if (Wire)
                Wire->Close();
            if (IdleTimer)
                IdleTimer->cancel();
            if (ConsentTimer)
                ConsentTimer->cancel();
            if (PaceTimer)
                PaceTimer->cancel();
            boost::system::error_code Error;
            if (Source)
                Source->cancel(Error);
            if (Writing)
                Writing->cancel(Error);
        }

        asio::awaitable<void> Send()
        {
            RequireDesktop();
            Phase(FilePhase::AwaitingPeer);
            co_await Wire->Write(Kind::FileOffer, OfferBody(Progress), CommandWait);
            const auto Reply = co_await Wire->Read(RecipientWait + 2s);
            if (Reply.Kind != Kind::FileDecision ||
                (Reply.Body.size() != 1 && Reply.Body.size() != 9) || Reply.Body[0] > 1)
                throw ProtocolError("invalid file decision");
            if (!Reply.Body[0])
            {
                Phase(FilePhase::Declined);
                co_return;
            }
            if (Reply.Body.size() == 9)
            {
                std::uint64_t ResumeOffset = 0;
                for (const auto Byte : std::span(Reply.Body).subspan(1, 8))
                    ResumeOffset = (ResumeOffset << 8) | Byte;
                if (ResumeOffset > Progress.Total)
                    throw ProtocolError("invalid file resume offset");
                Progress.Transferred = ResumeOffset;
            }
            Phase(FilePhase::Sending);
            Bytes Packet(HeaderSize + ChunkBytes);
            PaceTimer.emplace(co_await asio::this_coro::executor);

            struct ResetPace
            {
                std::optional<asio::steady_timer>& Timer;

                ~ResetPace()
                {
                    Timer.reset();
                }
            } Reset{PaceTimer};

            auto Due = Clock::now();
            unsigned PreviousRate = 0;
            while (Progress.Transferred < Progress.Total && Wire->Open())
            {
                const auto Rate = LimitKbps;
                const auto Chunk = Rate ? std::min<std::size_t>(ChunkBytes, Rate * 62u) : ChunkBytes;
                const auto Count = static_cast<std::size_t>(
                    std::min<std::uint64_t>(Chunk, Progress.Total - Progress.Transferred));
                if (Rate)
                {
                    const auto Now = Clock::now();
                    if (Rate != PreviousRate)
                        Due = Now;
                    Due = std::max(Due, Now - 2ms) +
                        std::chrono::microseconds((Count * 8000ull + Rate - 1) / Rate);
                    if (Due >= Now + 1ms || Count == Progress.Total - Progress.Transferred)
                    {
                        PaceTimer->expires_at(Due);
                        co_await PaceTimer->async_wait(asio::as_tuple(asio::use_awaitable));
                        if (!Wire->Open())
                            co_return;
                    }
                }
                PreviousRate = Rate;
                RequireDesktop();
                const auto Header = EncodeHeader(Kind::FileChunk, Count);
                std::ranges::copy(Header, Packet.begin());
                if (Source)
                    co_await asio::async_read_at(*Source, Progress.Transferred,
                        asio::buffer(Packet.data() + HeaderSize, Count), asio::use_awaitable);
                else
                    std::copy_n(Bitmap.data() + Progress.Transferred, Count, Packet.data() + HeaderSize);
                RequireDesktop();
                co_await Wire->WritePacket(std::span(Packet).first(HeaderSize + Count), CommandWait);
                Advance(Count);
            }
            const auto Receipt = co_await Wire->Read(CommandWait);
            if (Receipt.Kind != Kind::FileDone || !Receipt.Body.empty())
                throw ProtocolError("missing file receipt");
            Phase(FilePhase::Complete);
        }

        asio::awaitable<void> Receive(std::span<const std::uint8_t> Body, bool Resumable = false)
        {
            RequireDesktop();
            std::string Name;
            std::uint64_t Size = 0;
            std::uint64_t ResumeOffset = 0;
            if (Resumable)
            {
                auto Parsed = ParseResumeOffer(Body);
                Name = std::move(Parsed.Name);
                Size = Parsed.Size;
                ResumeOffset = Parsed.Offset;
            }
            else
            {
                auto Parsed = ParseOffer(Body);
                Name = std::move(Parsed.first);
                Size = Parsed.second;
            }
            const auto Executor = co_await asio::this_coro::executor;
            if (HasSource())
            {
                co_await Wire->Write(Kind::FileDecision, Bytes(1, 0), CommandWait);
                co_return;
            }
            Decision.reset();
            Progress = {true, FilePhase::Incoming, Progress.Id + 1, std::move(Name), Size, ResumeOffset};
            ConsentTimer.emplace(Executor, RecipientWait);
            Changed();
            using namespace asio::experimental::awaitable_operators;
            // During consent the peer is waiting for our answer. A readable socket here means it left or sent unexpected data.
            const auto Event = co_await (ConsentTimer->async_wait(asio::as_tuple(asio::use_awaitable)) ||
                Wire->Socket().async_wait(Tcp::socket::wait_read, asio::as_tuple(asio::use_awaitable)));
            ConsentTimer.reset();
            if (Event.index() == 1)
                throw ProtocolError("file offer was interrupted");
            if (!Wire->Open())
                co_return;
            if (!Decision || Decision->empty())
            {
                co_await Wire->Write(Kind::FileDecision, Bytes(1, 0), CommandWait);
                Phase(FilePhase::Declined);
                co_return;
            }
            RequireDesktop();
            PartialFile File(Executor, *Decision, Size);
            Writing = &File.Handle;

            struct ResetPointer
            {
                DiskFile*& File;

                ~ResetPointer()
                {
                    File = nullptr;
                }
            } Reset{Writing};

            const std::uint64_t EffectiveOffset = std::max(ResumeOffset, File.ExistingOffset);
            Progress.Transferred = EffectiveOffset;
            if (EffectiveOffset > 0 && EffectiveOffset < Size)
            {
                Bytes AcceptBody(9, 0);
                AcceptBody[0] = 1;
                for (int Shift = 56, Index = 1; Shift >= 0; Shift -= 8, ++Index)
                    AcceptBody[Index] = static_cast<std::uint8_t>((EffectiveOffset >> Shift) & 0xFFu);
                co_await Wire->Write(Kind::FileDecision, std::move(AcceptBody), CommandWait);
            }
            else
            {
                co_await Wire->Write(Kind::FileDecision, Bytes(1, 1), CommandWait);
            }
            Phase(FilePhase::Receiving);
            Bytes Chunk;
            while (Progress.Transferred < Progress.Total)
            {
                const auto Kind = co_await Wire->ReadInto(Chunk, CommandWait);
                if (Kind != Kind::FileChunk || Chunk.empty() || Chunk.size() > ChunkBytes ||
                    Chunk.size() > Progress.Total - Progress.Transferred)
                    throw ProtocolError("invalid file chunk");
                RequireDesktop();
                co_await asio::async_write_at(File.Handle, Progress.Transferred, asio::buffer(Chunk),
                    asio::use_awaitable);
                Advance(Chunk.size());
            }
            if (!Wire->Open())
                co_return;
            RequireDesktop();
            File.Commit(*Decision);
            Phase(FilePhase::Complete);
            co_await Wire->Write(Kind::FileDone, {}, CommandWait);
        }
    };

    FileLink::FileLink(std::function<void()> Changed, std::function<bool()> DesktopAvailable)
        : Implementation(std::make_unique<State>(std::move(Changed), std::move(DesktopAvailable)))
    {
    }

    FileLink::~FileLink() = default;

    bool FileLink::Running() const
    {
        return Implementation->Wire != nullptr;
    }

    bool FileLink::Available() const
    {
        return Running() && Implementation->Wire->Open() && !Implementation->Closed;
    }

    bool FileLink::Transferring() const
    {
        return Busy(Implementation->Progress.Phase);
    }

    FileProgress FileLink::Progress() const
    {
        return Implementation->Progress;
    }

    void FileLink::SetRateLimit(unsigned Kbps)
    {
        Implementation->LimitKbps = Kbps;
    }

    asio::awaitable<void> FileLink::Run(std::shared_ptr<ControlChannel> Channel, bool Host)
    {
        auto& State = *Implementation;
        if (State.Closed || Running() || !State.DesktopAvailable())
            co_return;
        State.Wire = std::move(Channel);
        State.Progress.Available = true;
        State.Changed();
        try
        {
            const auto Executor = co_await asio::this_coro::executor;
            if (Host)
                co_await State.Wire->Write(Kind::FileLink, {}, CommandWait);
            else
                State.IdleTimer.emplace(Executor);
            while (Available())
            {
                if (!Host && State.HasSource())
                {
                    co_await State.Send();
                    State.ClearSource();
                    continue;
                }
                if (!Host)
                {
                    if (!State.PeerQueued)
                    {
                        State.IdleTimer->expires_after(FileKeepalive);
                        co_await State.IdleTimer->async_wait(asio::as_tuple(asio::use_awaitable));
                        if (!Available())
                            break;
                        if (State.HasSource())
                            continue;
                    }
                    State.PeerQueued = false;
                    co_await State.Wire->Write(Kind::FilePoll, {}, CommandWait);
                }
                const auto Frame = co_await State.Wire->Read(Host ? FileKeepalive * 2 : CommandWait);
                if (Frame.Kind == Kind::FileOffer || Frame.Kind == Kind::FileResumeOffer)
                {
                    co_await State.Receive(Frame.Body, Frame.Kind == Kind::FileResumeOffer);
                }
                else if (Frame.Kind != Kind::FilePoll || !Frame.Body.empty())
                {
                    throw ProtocolError("invalid file channel message");
                }
                else if (Host)
                {
                    if (State.HasSource())
                    {
                        co_await State.Send();
                        State.ClearSource();
                    }
                    else
                        co_await State.Wire->Write(Kind::FilePoll, {}, CommandWait);
                }
            }
        }
        catch (const std::exception&)
        {
        }
        State.Wire->Close();
        State.Wire.reset();
        State.ClearSource();
        State.IdleTimer.reset();
        State.ConsentTimer.reset();
        State.PeerQueued = false;
        State.Progress.Available = false;
        if (Busy(State.Progress.Phase))
            State.Progress.Phase = FilePhase::Failed;
        State.Changed();
    }

    void FileLink::OfferBitmap(Bytes Bitmap)
    {
        auto& State = *Implementation;
        if (!Available() || !State.DesktopAvailable() || Busy(State.Progress.Phase) || Bitmap.empty() ||
            Bitmap.size() > 16 * 1024 * 1024)
            return;
        State.Progress = {true, FilePhase::Queued, State.Progress.Id + 1, "剪贴板图片.bmp", Bitmap.size(), 0};
        State.Bitmap = std::move(Bitmap);
        if (State.IdleTimer)
            State.IdleTimer->cancel();
        State.Changed();
    }

    void FileLink::Offer(const std::filesystem::path& Path)
    {
        auto& State = *Implementation;
        if (!Available() || !State.DesktopAvailable() || Busy(State.Progress.Phase))
            return;
        State.Progress = {true, FilePhase::Queued, State.Progress.Id + 1, Utf8(Path.filename().wstring()), 0,
            0};
        try
        {
            if (!ValidFileName(State.Progress.Name))
                throw std::runtime_error("invalid filename");
            auto Source = std::make_unique<DiskFile>(State.Wire->Socket().get_executor());
            const auto Handle = AssignFile(*Source, Path, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
            LARGE_INTEGER Size{};
            if (GetFileType(Handle) != FILE_TYPE_DISK || !GetFileSizeEx(Handle, &Size) || Size.QuadPart < 0)
            {
                throw std::runtime_error("not a regular file");
            }
            State.Progress.Total = static_cast<std::uint64_t>(Size.QuadPart);
            State.Source = std::move(Source);
            if (State.IdleTimer)
                State.IdleTimer->cancel();
            State.Changed();
        }
        catch (const std::exception&)
        {
            State.Phase(FilePhase::Failed);
        }
    }

    void FileLink::PeerHasOffer()
    {
        auto& State = *Implementation;
        State.PeerQueued = true;
        if (State.IdleTimer)
            State.IdleTimer->cancel();
    }

    void FileLink::Decide(std::uint64_t Id, std::optional<std::filesystem::path> Destination)
    {
        auto& State = *Implementation;
        if (!Available() || State.Progress.Phase != FilePhase::Incoming || State.Progress.Id != Id ||
            State.Decision)
            return;
        State.Decision = Destination.value_or(std::filesystem::path{});
        if (State.ConsentTimer)
            State.ConsentTimer->expires_at(Clock::now());
    }

    void FileLink::Cancel(std::uint64_t Id)
    {
        auto& State = *Implementation;
        if (!Available() || !Busy(State.Progress.Phase) || State.Progress.Id != Id)
            return;
        State.Interrupt();
        State.Progress.Available = false;
        State.Phase(FilePhase::Cancelled);
    }

    void FileLink::Close()
    {
        Implementation->Closed = true;
        Implementation->Interrupt();
    }

} // namespace lr::windows
