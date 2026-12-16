#include <LanRemote/Core/Detail/WireCodec.hpp>
#include <LanRemote/Terminal/TerminalHost.hpp>
#include <LanRemote/Terminal/Terminal.hpp>

#include <openssl/rand.h>

#include <algorithm>

namespace lr::terminal
{
    namespace
    {
        using namespace std::chrono_literals;
        constexpr auto WriteWait = 5s;
        constexpr auto Retention = 10min;

        auto Number(std::span<const std::uint8_t> BytesValue) -> std::uint64_t
        {
            std::uint64_t Value = 0;
            for (const auto Octet : BytesValue)
            {
                Value = (Value << 8) | Octet;
            }
            return Value;
        }

        auto Append(Bytes& Body, std::uint64_t Value, unsigned Count) -> void
        {
            while (Count)
            {
                --Count;
                Body.push_back(static_cast<std::uint8_t>(Value >> (Count * 8)));
            }
        }

        auto EpochNowSec() -> std::uint64_t
        {
            const auto Now = std::chrono::system_clock::now();
            return static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::seconds>(Now.time_since_epoch()).count());
        }

        auto HexDigest(const Digest& Value) -> std::string
        {
            static constexpr char Digits[] = "0123456789abcdef";
            std::string Out;
            Out.reserve(Value.size() * 2);
            for (const auto Byte : Value)
            {
                Out.push_back(Digits[Byte >> 4]);
                Out.push_back(Digits[Byte & 0x0f]);
            }
            return Out;
        }

        auto CleanTsvField(std::string_view Text) -> std::string
        {
            std::string Out;
            Out.reserve(Text.size());
            for (const char Ch : Text)
            {
                if (Ch != '\t' && Ch != '\r' && Ch != '\n')
                    Out.push_back(Ch);
            }
            return Out;
        }

        auto SafeDirectoryText(std::span<const std::uint8_t> Text) -> bool
        {
            if (!ValidClipboardText(Text)) return false;
            for (std::size_t I = 0; I < Text.size(); ++I)
            {
                if (Text[I] < 32 || Text[I] == 127 ||
                    (Text[I] == 0xc2 && I + 1 < Text.size() && Text[I + 1] < 0xa0)) return false;
                if (Text[I] == 0xe2 && I + 2 < Text.size() &&
                    ((Text[I + 1] == 0x80 && Text[I + 2] >= 0xa8 && Text[I + 2] <= 0xae) ||
                     (Text[I + 1] == 0x81 && Text[I + 2] >= 0xa6 && Text[I + 2] <= 0xa9))) return false;
            }
            return true;
        }
    }

    struct TerminalHost::Entry
    {
        Entry(asio::any_io_executor Executor, unsigned Columns, unsigned Rows, const std::filesystem::path& Directory,
            std::string Label)
            : Shell(std::make_unique<Terminal>(Columns, Rows, Directory)), Expiry(Executor),
              DirectoryLabel(std::move(Label)), LastActivityEpochSec(EpochNowSec()), Width(Columns), Height(Rows)
        {
            if (RAND_bytes(Token.data(), static_cast<int>(Token.size())) != 1)
            {
                throw std::runtime_error("terminal identity unavailable");
            }
        }

        std::unique_ptr<Terminal> Shell;
        asio::steady_timer Expiry;
        Digest Token{};
        Peer Owner;
        std::shared_ptr<ControlChannel> Writer;
        std::string DirectoryLabel;
        std::uint64_t LastActivityEpochSec = 0;
        std::uint32_t SpectatorCount = 0;
        std::optional<int> LastExitCode;
        unsigned Width, Height;
    };

    auto ParseOsc133ExitCode(std::span<const std::uint8_t> Chunk) -> std::optional<int>
    {
        // Matches ESC ] 133 ; D [;<code>] (BEL | ESC \)
        static constexpr std::uint8_t Prefix[] = {0x1b, ']', '1', '3', '3', ';', 'D'};
        if (Chunk.size() < sizeof(Prefix) + 1)
            return std::nullopt;
        std::optional<int> LastCode;
        for (std::size_t I = 0; I + sizeof(Prefix) < Chunk.size(); ++I)
        {
            bool Match = true;
            for (std::size_t K = 0; K < sizeof(Prefix); ++K)
            {
                if (Chunk[I + K] != Prefix[K])
                {
                    Match = false;
                    break;
                }
            }
            if (!Match)
                continue;
            std::size_t Pos = I + sizeof(Prefix);
            int Code = 0;
            bool HasDigits = false;
            bool Negative = false;
            if (Pos < Chunk.size() && Chunk[Pos] == ';')
            {
                ++Pos;
                if (Pos < Chunk.size() && Chunk[Pos] == '-')
                {
                    Negative = true;
                    ++Pos;
                }
                while (Pos < Chunk.size() && Chunk[Pos] >= '0' && Chunk[Pos] <= '9')
                {
                    HasDigits = true;
                    Code = Code * 10 + (Chunk[Pos] - '0');
                    ++Pos;
                }
            }
            const bool BelTerm = Pos < Chunk.size() && Chunk[Pos] == 0x07;
            const bool StTerm = Pos + 1 < Chunk.size() && Chunk[Pos] == 0x1b && Chunk[Pos + 1] == '\\';
            if (BelTerm || StTerm)
            {
                LastCode = HasDigits ? (Negative ? -Code : Code) : 0;
                I = Pos;
            }
        }
        return LastCode;
    }

    auto EncodeTerminalInventory(const std::vector<TerminalInfo>& Items) -> Bytes
    {
        std::string Text;
        for (const auto& Item : Items)
        {
            Text += std::to_string(Item.Id) + "\t";
            Text += std::to_string(Item.Pid) + "\t";
            Text += CleanTsvField(Item.Peer) + "\t";
            Text += (Item.Attached ? "1" : "0");
            Text += "\t" + CleanTsvField(Item.ShellName) + "\t";
            Text += CleanTsvField(Item.DirectoryLabel) + "\t";
            Text += std::to_string(Item.LastActivityEpochSec) + "\t";
            Text += std::to_string(Item.SpectatorCount) + "\t";
            Text += Item.LastExitCode ? std::to_string(*Item.LastExitCode) : "";
            Text += "\t" + Item.TokenHex + "\n";
        }
        return Bytes(Text.begin(), Text.end());
    }

    TerminalHost::TerminalHost(std::function<void()> Changed, std::function<bool()> UserAvailable)
        : Changed_(std::move(Changed)), UserAvailable_(std::move(UserAvailable)) {}

    auto TerminalHost::Inventory() const -> std::vector<TerminalInfo>
    {
        std::vector<TerminalInfo> Result;
        for (const auto& [Id, Item] : Entries_)
        {
            TerminalInfo Info;
            Info.Id = Id;
            Info.Pid = Item->Shell->ProcessId();
            Info.Peer = Item->Owner.Name;
            Info.Attached = Item->Writer != nullptr;
            Info.DirectoryLabel = Item->DirectoryLabel;
            Info.ShellName = Item->Shell->Name();
            Info.LastActivityEpochSec = Item->LastActivityEpochSec;
            Info.SpectatorCount = Item->SpectatorCount;
            Info.LastExitCode = Item->LastExitCode;
            Info.TokenHex = HexDigest(Item->Token);
            Result.push_back(std::move(Info));
        }
        return Result;
    }

    auto TerminalHost::End(std::uint64_t Id) -> void
    {
        const auto Found = Entries_.find(Id);
        if (Found != Entries_.end())
        {
            auto Item = std::move(Found->second);
            Entries_.erase(Found);
            Item->Expiry.cancel();
            if (Item->Writer)
            {
                Item->Writer->Close();
            }
            Item->Shell.reset();
            Changed_();
        }
    }

    auto TerminalHost::Revoke(const Digest& PeerId) -> void
    {
        for (auto It = Entries_.begin(); It != Entries_.end();)
        {
            const auto Current = It++;
            if (Current->second->Owner.Fingerprint == PeerId)
            {
                End(Current->first);
            }
        }
    }

    auto TerminalHost::Clear() -> void
    {
        while (!Entries_.empty())
        {
            End(Entries_.begin()->first);
        }
    }

    auto ReadOpenRequest(const Message& Frame) -> OpenRequest
    {
        const std::span<const std::uint8_t> Body(Frame.Body);
        const bool Project = Frame.Kind == Kind::OpenProjectTerminal;
        if (Project ? Body.size() <= 4 || Body.size() > 1028 :
            Frame.Kind != Kind::OpenTerminal || (Body.size() != 4 && Body.size() != 36 && Body.size() != 37))
        {
            throw ProtocolError("invalid terminal request");
        }
        const auto Columns = static_cast<unsigned>(Number(Body.first(2)));
        const auto Rows = static_cast<unsigned>(Number(Body.subspan(2, 2)));
        if (!Columns || Columns > 600 || !Rows || Rows > 300) throw ProtocolError("invalid terminal grid");
        OpenRequest Result{Columns, Rows, {}, {}, {}, false, false};
        if (Project)
        {
            const auto Text = Body.subspan(4);
            Result.DirectoryLabel.assign(Text.begin(), Text.end());
            const auto& Path = Result.DirectoryLabel;
            if (!SafeDirectoryText(Text))
            {
                throw ProtocolError("invalid project label");
            }
#ifdef _WIN32
            if (Path.size() < 3 || !((Path[0] >= 'a' && Path[0] <= 'z') || (Path[0] >= 'A' && Path[0] <= 'Z')) ||
                Path[1] != ':' || (Path[2] != '/' && Path[2] != '\\'))
#else
            if (Path.front() != '/')
#endif
            {
                throw ProtocolError("absolute project directory required");
            }
            Result.Directory = std::filesystem::path(std::u8string(Text.begin(), Text.end()));
        }
        else if (Body.size() == 36 || Body.size() == 37)
        {
            Result.Resume.emplace();
            std::ranges::copy(Body.subspan(4, 32), Result.Resume->begin());
            if (Body.size() == 37)
            {
                if (Body[36] == 1)
                    Result.ReadOnlySpectator = true;
                else if (Body[36] == 2)
                    Result.TakeoverWriter = true;
                else
                    throw ProtocolError("invalid terminal resume mode");
            }
        }
        return Result;
    }

    auto TerminalHost::Run(std::shared_ptr<ControlChannel> Wire, Peer Owner, OpenRequest Request)
        -> asio::awaitable<void>
    {
        std::error_code Error;
        if (!Request.Directory.empty() && !std::filesystem::is_directory(Request.Directory, Error))
        {
            co_await Wire->Write(Kind::Reject, Bytes(1, static_cast<std::uint8_t>(Rejection::Unavailable)), WriteWait);
            co_return;
        }
        std::uint64_t Id = 0;
        std::shared_ptr<Entry> Item;
        bool Spectator = false;
        if (Request.Resume)
        {
            for (const auto& [SavedId, Saved] : Entries_)
            {
                if (Saved->Owner.Fingerprint == Owner.Fingerprint && Saved->Token == *Request.Resume)
                {
                    if (Request.ReadOnlySpectator)
                    {
                        Id = SavedId;
                        Item = Saved;
                        Spectator = true;
                        break;
                    }
                    if (!Saved->Writer || Request.TakeoverWriter)
                    {
                        if (Saved->Writer && Request.TakeoverWriter)
                        {
                            Saved->Writer->Close();
                            Saved->Writer.reset();
                        }
                        Id = SavedId;
                        Item = Saved;
                        break;
                    }
                }
            }
            if (!Item)
            {
                co_await Wire->Write(Kind::Reject, Bytes(1, static_cast<std::uint8_t>(Rejection::Unavailable)),
                    WriteWait);
                co_return;
            }
        }
        else
        {
            if (Entries_.size() >= 6)
            {
                co_await Wire->Write(Kind::Reject, Bytes(1, static_cast<std::uint8_t>(Rejection::Busy)),
                    WriteWait);
                co_return;
            }
            Item = std::make_shared<Entry>(co_await asio::this_coro::executor, Request.Columns, Request.Rows,
                Request.Directory, Request.DirectoryLabel);
            Item->Owner = std::move(Owner);
            Id = ++Sequence_;
            Entries_.emplace(Id, Item);
        }
        Item->Expiry.cancel();
        if (Spectator)
            ++Item->SpectatorCount;
        else
            Item->Writer = Wire;
        Item->LastActivityEpochSec = EpochNowSec();
        Changed_();
        try
        {
            Bytes Ready(Item->Token.begin(), Item->Token.end());
            Append(Ready, Item->Shell->ProcessId(), 4);
            const auto ReplayUntil = Request.Resume ? Item->Shell->OutputSize() : 0;
            Append(Ready, ReplayUntil, 8);
            const auto ShellName = Item->Shell->Name();
            Ready.insert(Ready.end(), ShellName.begin(), ShellName.end());
            co_await Wire->Write(Kind::TerminalReady, std::move(Ready), WriteWait);
            while (Entries_.contains(Id) && UserAvailable_())
            {
                const auto Message = co_await Wire->Read(15s);
                if (!Entries_.contains(Id) || !UserAvailable_())
                {
                    break;
                }
                if (Message.Kind == Kind::TerminalEnd && Message.Body.empty())
                {
                    if (!Spectator)
                    {
                        Item->Writer.reset();
                        End(Id);
                    }
                    co_await Wire->Write(Kind::TerminalEnd, {}, WriteWait);
                    co_return;
                }
                if (Message.Kind != Kind::TerminalPoll || Message.Body.size() < 12 || Message.Body.size() > 4108)
                {
                    break;
                }
                const std::span<const std::uint8_t> Poll(Message.Body);
                const auto Width = static_cast<unsigned>(Number(Poll.subspan(8, 2)));
                const auto Height = static_cast<unsigned>(Number(Poll.subspan(10, 2)));
                const auto Offset = Number(Poll.first(8));
                if (!Spectator && Offset >= ReplayUntil && (Width != Item->Width || Height != Item->Height))
                {
                    Item->Shell->Resize(Width, Height);
                    Item->Width = Width;
                    Item->Height = Height;
                }
                constexpr std::uint8_t Prefix = 9;
                auto Output = Item->Shell->Read(Offset, Prefix);
                if (Output.Data.size() > Prefix)
                {
                    Item->LastActivityEpochSec = EpochNowSec();
                    if (const auto ExitCode = ParseOsc133ExitCode(std::span(Output.Data).subspan(Prefix)))
                    {
                        Item->LastExitCode = *ExitCode;
                        Changed_();
                    }
                }
                if (!Spectator && !Output.Ended && Offset >= ReplayUntil)
                {
                    const auto InputSpan = Poll.subspan(12);
                    if (!InputSpan.empty())
                        Item->LastActivityEpochSec = EpochNowSec();
                    Item->Shell->Input(InputSpan);
                }
                lr::detail::WriteBe64(Output.Data.data(), Output.Offset);
                Output.Data[8] = Output.Ended ? 1 : 0;
                co_await Wire->Write(Kind::TerminalOutput, std::move(Output.Data), WriteWait);
                if (Output.Ended)
                {
                    if (!Spectator)
                        End(Id);
                    co_return;
                }
            }
        }
        catch (const std::exception&)
        {
            // The next attachment is authenticated and explicitly approved again.
        }
        if (Entries_.contains(Id))
        {
            if (Spectator)
            {
                if (Item->SpectatorCount > 0)
                    --Item->SpectatorCount;
                Changed_();
                co_return;
            }
            if (Item->Writer == Wire)
                Item->Writer.reset();
            if (!Item->Writer)
            {
                Item->Expiry.expires_after(Retention);
                Item->Expiry.async_wait([this, Id](boost::system::error_code Error)
                    {
                        const auto Found = Entries_.find(Id);
                        if (!Error && Found != Entries_.end() && !Found->second->Writer &&
                            Found->second->Expiry.expiry() <= Clock::now())
                        {
                            End(Id);
                        }
                    });
            }
            Changed_();
        }
    }
}
