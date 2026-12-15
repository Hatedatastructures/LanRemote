#include <LanRemote/Platform/Windows/Detail/RichClipboard.hpp>
#include <LanRemote/Platform/Windows/System.hpp>

#include <openssl/evp.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <fstream>
#include <memory>
#include <set>

namespace lr::windows
{
    namespace
    {

        constexpr std::size_t RichChunkBytes = 32 * 1024;

        auto WriteU16(Bytes& Out, std::uint16_t Value)
            -> void
        {
            Out.push_back(static_cast<std::uint8_t>(Value >> 8));
            Out.push_back(static_cast<std::uint8_t>(Value));
        }

        auto WriteU64(Bytes& Out, std::uint64_t Value)
            -> void
        {
            for (int Shift = 56; Shift >= 0; Shift -= 8)
            {
                Out.push_back(static_cast<std::uint8_t>(Value >> Shift));
            }
        }

        auto ReadU16(std::span<const std::uint8_t>& Data)
            -> std::uint16_t
        {
            if (Data.size() < 2)
            {
                throw ProtocolError("truncated clipboard u16");
            }
            const auto Value = static_cast<std::uint16_t>((std::uint16_t{Data[0]} << 8) | Data[1]);
            Data = Data.subspan(2);
            return Value;
        }

        auto ReadU64(std::span<const std::uint8_t>& Data)
            -> std::uint64_t
        {
            if (Data.size() < 8)
            {
                throw ProtocolError("truncated clipboard u64");
            }
            std::uint64_t Value = 0;
            for (std::size_t Index = 0; Index < 8; ++Index)
            {
                Value = (Value << 8) | Data[Index];
            }
            Data = Data.subspan(8);
            return Value;
        }

        auto ValidPathSegment(std::string_view Segment)
            -> bool
        {
            const auto Text = Wide(Segment);
            if (Text.empty() || Text.size() > 255 || Text == L"." || Text == L".." ||
                Text.front() == L' ' || Text.back() == L' ' || Text.back() == L'.')
            {
                return false;
            }
            return std::ranges::none_of(Text,
                [](wchar_t C)
                {
                    return C < 32 || (C >= 0x7f && C <= 0x9f) || (C >= 0x202a && C <= 0x202e) ||
                        (C >= 0x2066 && C <= 0x2069) ||
                        std::wstring_view(L"<>:\"/\\|?*").find(C) != std::wstring_view::npos;
                });
        }

        auto ValidRelativePath(std::string_view Relative)
            -> bool
        {
            if (Relative.empty() || Relative.size() > 512 || Relative.front() == '/' ||
                Relative.back() == '/')
            {
                return false;
            }
            std::size_t Start = 0;
            unsigned Depth = 0;
            while (Start < Relative.size())
            {
                const auto Slash = Relative.find('/', Start);
                const auto Segment =
                    Slash == std::string_view::npos ? Relative.substr(Start) : Relative.substr(Start, Slash - Start);
                if (!ValidPathSegment(Segment) || ++Depth > 16)
                {
                    return false;
                }
                if (Slash == std::string_view::npos)
                {
                    break;
                }
                Start = Slash + 1;
            }
            return true;
        }

        auto RelativeToPath(const std::filesystem::path& Base, std::string_view Relative)
            -> std::filesystem::path
        {
            auto Result = Base;
            std::size_t Start = 0;
            while (Start < Relative.size())
            {
                const auto Slash = Relative.find('/', Start);
                const auto Segment =
                    Slash == std::string_view::npos ? Relative.substr(Start) : Relative.substr(Start, Slash - Start);
                Result /= Wide(Segment);
                if (Slash == std::string_view::npos)
                {
                    break;
                }
                Start = Slash + 1;
            }
            return Result;
        }

        auto TopLevelSegment(std::string_view Relative)
            -> std::string_view
        {
            const auto Slash = Relative.find('/');
            return Slash == std::string_view::npos ? Relative : Relative.substr(0, Slash);
        }

        auto HashTagPayload(std::string_view Tag, std::span<const std::uint8_t> Data)
            -> Digest
        {
            const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> Context(
                EVP_MD_CTX_new(), EVP_MD_CTX_free);
            if (!Context || EVP_DigestInit_ex(Context.get(), EVP_sha256(), nullptr) != 1 ||
                EVP_DigestUpdate(Context.get(), Tag.data(), Tag.size()) != 1 ||
                (!Data.empty() && EVP_DigestUpdate(Context.get(), Data.data(), Data.size()) != 1))
            {
                return {};
            }
            Digest Result{};
            unsigned int Length = 0;
            (void)EVP_DigestFinal_ex(Context.get(), Result.data(), &Length);
            return Result;
        }

        auto CaptureFilesSnapshot(void* Window)
            -> ClipboardSnapshot
        {
            const auto Roots = ClipboardFiles(Window, MaxRichClipboardFiles);
            if (Roots.empty())
            {
                return {};
            }
            ClipboardSnapshot Snapshot;
            Snapshot.Kind = ClipboardPayloadKind::Files;
            const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> HashContext(
                EVP_MD_CTX_new(), EVP_MD_CTX_free);
            constexpr std::string_view Tag = "LRCLIP-FILES-V1|";
            if (!HashContext || EVP_DigestInit_ex(HashContext.get(), EVP_sha256(), nullptr) != 1 ||
                EVP_DigestUpdate(HashContext.get(), Tag.data(), Tag.size()) != 1)
            {
                return {};
            }

            std::set<std::string> UsedTopNames;
            const auto RecordEntry = [&](std::string Relative, std::uint64_t Size, bool IsDir,
                                         const std::filesystem::path& LocalPath) -> bool
            {
                if (!ValidRelativePath(Relative) || Snapshot.Entries.size() >= MaxRichClipboardFiles ||
                    Snapshot.TotalBytes + Size > MaxRichClipboardFileBytes)
                {
                    return false;
                }
                std::error_code TimeError;
                const auto WriteTime = std::filesystem::last_write_time(LocalPath, TimeError);
                const auto Stamp = TimeError ? 0ll : static_cast<long long>(WriteTime.time_since_epoch().count());
                (void)EVP_DigestUpdate(HashContext.get(), Relative.data(), Relative.size());
                const std::uint8_t Flag = IsDir ? 1u : 0u;
                (void)EVP_DigestUpdate(HashContext.get(), &Flag, 1);
                (void)EVP_DigestUpdate(HashContext.get(), &Size, sizeof(Size));
                (void)EVP_DigestUpdate(HashContext.get(), &Stamp, sizeof(Stamp));

                Snapshot.Entries.push_back({std::move(Relative), Size, IsDir});
                if (!IsDir)
                {
                    Snapshot.TotalBytes += Size;
                    Snapshot.SourcePaths.push_back(LocalPath);
                }
                return true;
            };

            for (const auto& Root : Roots)
            {
                std::error_code RootError;
                const auto Status = std::filesystem::symlink_status(Root, RootError);
                if (RootError || std::filesystem::is_symlink(Status))
                {
                    continue;
                }
                const auto RootName = Utf8(Root.filename().wstring());
                if (!ValidPathSegment(RootName) || !UsedTopNames.insert(RootName).second)
                {
                    continue;
                }
                if (std::filesystem::is_regular_file(Status))
                {
                    std::error_code SizeError;
                    const auto Size = std::filesystem::file_size(Root, SizeError);
                    if (SizeError || !RecordEntry(RootName, Size, false, Root))
                    {
                        return {};
                    }
                }
                else if (std::filesystem::is_directory(Status))
                {
                    if (!RecordEntry(RootName, 0, true, Root))
                    {
                        return {};
                    }
                    const auto Options = std::filesystem::directory_options::skip_permission_denied;
                    std::error_code IterError;
                    for (std::filesystem::recursive_directory_iterator It(Root, Options, IterError), End;
                        !IterError && It != End; It.increment(IterError))
                    {
                        std::error_code EntryError;
                        const auto ChildStatus = It->symlink_status(EntryError);
                        if (EntryError || std::filesystem::is_symlink(ChildStatus))
                        {
                            continue;
                        }
                        const auto RelPath = std::filesystem::relative(It->path(), Root, EntryError);
                        if (EntryError)
                        {
                            continue;
                        }
                        std::string Relative = RootName;
                        for (const auto& Part : RelPath)
                        {
                            Relative.push_back('/');
                            Relative += Utf8(Part.wstring());
                        }
                        if (std::filesystem::is_directory(ChildStatus))
                        {
                            if (!RecordEntry(std::move(Relative), 0, true, It->path()))
                            {
                                return {};
                            }
                        }
                        else if (std::filesystem::is_regular_file(ChildStatus))
                        {
                            const auto Size = It->file_size(EntryError);
                            if (EntryError)
                            {
                                continue;
                            }
                            if (!RecordEntry(std::move(Relative), Size, false, It->path()))
                            {
                                return {};
                            }
                        }
                    }
                }
            }

            if (Snapshot.Entries.empty())
            {
                return {};
            }
            unsigned int DigestLen = 0;
            (void)EVP_DigestFinal_ex(HashContext.get(), Snapshot.Hash.data(), &DigestLen);
            // 校验元数据能装入单个控制帧。
            if (EncodeClipboardMeta(Snapshot).size() > MaxMessage)
            {
                return {};
            }
            return Snapshot;
        }

    } // namespace

    auto CaptureRichClipboard(void* Window)
        -> ClipboardSnapshot
    {
        const auto Kind = ClassifyClipboard(Window);
        if (Kind == ClipboardKind::File)
        {
            auto Snapshot = CaptureFilesSnapshot(Window);
            if (Snapshot.Kind == ClipboardPayloadKind::Empty)
            {
                if (!OpenClipboard(static_cast<HWND>(Window)))
                    Snapshot.Busy = true;
                else
                    CloseClipboard();
            }
            return Snapshot;
        }
        if (Kind == ClipboardKind::Image)
        {
            auto Png = ReadImageClipboardPng(Window, MaxRichClipboardImageBytes);
            if (Png.empty())
            {
                ClipboardSnapshot Snapshot;
                if (!OpenClipboard(static_cast<HWND>(Window)))
                    Snapshot.Busy = true;
                else
                    CloseClipboard();
                return Snapshot;
            }
            ClipboardSnapshot Snapshot;
            Snapshot.Kind = ClipboardPayloadKind::ImagePng;
            Snapshot.Hash = HashTagPayload("LRCLIP-PNG-V1|", Png);
            Snapshot.TotalBytes = Png.size();
            Snapshot.InlineData = std::move(Png);
            return Snapshot;
        }
        if (Kind == ClipboardKind::Text || Kind == ClipboardKind::Link)
        {
            auto Content = ReadTextClipboardFull(Window, MaxRichClipboardTextBytes);
            if (Content.Result != ClipboardResult::Success || Content.Text.empty())
            {
                ClipboardSnapshot Snapshot;
                if (Content.Result == ClipboardResult::Unavailable)
                    Snapshot.Busy = true;
                return Snapshot;
            }
            ClipboardSnapshot Snapshot;
            Snapshot.Kind = ClipboardPayloadKind::Text;
            Snapshot.Hash = HashTagPayload("LRCLIP-TEXT-V1|", Content.Text);
            Snapshot.TotalBytes = Content.Text.size();
            Snapshot.InlineData = std::move(Content.Text);
            return Snapshot;
        }
        return {};
    }

    auto EncodeClipboardMeta(const ClipboardSnapshot& Snapshot)
        -> Bytes
    {
        Bytes Out;
        Out.reserve(64 + Snapshot.Entries.size() * 48);
        Out.push_back(static_cast<std::uint8_t>(Snapshot.Kind));
        if (Snapshot.Kind == ClipboardPayloadKind::Empty)
        {
            return Out;
        }
        Out.insert(Out.end(), Snapshot.Hash.begin(), Snapshot.Hash.end());
        WriteU64(Out, Snapshot.TotalBytes);
        WriteU16(Out, static_cast<std::uint16_t>(Snapshot.Entries.size()));
        for (const auto& Entry : Snapshot.Entries)
        {
            Out.push_back(Entry.IsDirectory ? 1u : 0u);
            WriteU64(Out, Entry.IsDirectory ? 0ull : Entry.Size);
            WriteU16(Out, static_cast<std::uint16_t>(Entry.RelativePath.size()));
            Out.insert(Out.end(), Entry.RelativePath.begin(), Entry.RelativePath.end());
        }
        if (Out.size() > MaxMessage)
        {
            throw ProtocolError("clipboard metadata exceeds control frame limit");
        }
        return Out;
    }

    auto DecodeClipboardMeta(std::span<const std::uint8_t> Body)
        -> ClipboardSnapshot
    {
        if (Body.empty())
        {
            throw ProtocolError("empty clipboard metadata");
        }
        const auto RawKind = Body.front();
        Body = Body.subspan(1);
        if (RawKind > static_cast<std::uint8_t>(ClipboardPayloadKind::Files))
        {
            throw ProtocolError("invalid clipboard payload kind");
        }
        ClipboardSnapshot Snapshot;
        Snapshot.Kind = static_cast<ClipboardPayloadKind>(RawKind);
        if (Snapshot.Kind == ClipboardPayloadKind::Empty)
        {
            if (!Body.empty())
            {
                throw ProtocolError("unexpected trailing bytes in empty clipboard metadata");
            }
            return Snapshot;
        }
        if (Body.size() < Snapshot.Hash.size() + 10)
        {
            throw ProtocolError("truncated clipboard metadata");
        }
        std::ranges::copy(Body.first(Snapshot.Hash.size()), Snapshot.Hash.begin());
        Body = Body.subspan(Snapshot.Hash.size());
        Snapshot.TotalBytes = ReadU64(Body);
        const auto EntryCount = ReadU16(Body);

        if (Snapshot.Kind == ClipboardPayloadKind::Text)
        {
            if (EntryCount != 0 || Snapshot.TotalBytes == 0 || Snapshot.TotalBytes > MaxRichClipboardTextBytes ||
                !Body.empty())
            {
                throw ProtocolError("invalid text clipboard metadata");
            }
            return Snapshot;
        }
        if (Snapshot.Kind == ClipboardPayloadKind::ImagePng)
        {
            if (EntryCount != 0 || Snapshot.TotalBytes == 0 || Snapshot.TotalBytes > MaxRichClipboardImageBytes ||
                !Body.empty())
            {
                throw ProtocolError("invalid image clipboard metadata");
            }
            return Snapshot;
        }

        // Files
        if (EntryCount == 0 || EntryCount > MaxRichClipboardFiles || Snapshot.TotalBytes > MaxRichClipboardFileBytes)
        {
            throw ProtocolError("invalid file clipboard metadata");
        }
        std::uint64_t SumSize = 0;
        std::set<std::string> SeenPaths;
        Snapshot.Entries.reserve(EntryCount);
        for (std::uint16_t Index = 0; Index < EntryCount; ++Index)
        {
            if (Body.empty())
            {
                throw ProtocolError("truncated clipboard file entry");
            }
            const auto Flag = Body.front();
            Body = Body.subspan(1);
            if (Flag > 1)
            {
                throw ProtocolError("invalid clipboard file entry flag");
            }
            const bool IsDir = Flag != 0;
            const auto Size = ReadU64(Body);
            const auto PathLen = ReadU16(Body);
            if (Body.size() < PathLen)
            {
                throw ProtocolError("truncated clipboard file path");
            }
            auto Relative = String(Body.first(PathLen));
            Body = Body.subspan(PathLen);
            if (!ValidRelativePath(Relative) || (IsDir && Size != 0) || !SeenPaths.insert(Relative).second)
            {
                throw ProtocolError("invalid clipboard relative path");
            }
            if (SumSize + Size > MaxRichClipboardFileBytes)
            {
                throw ProtocolError("clipboard file payload exceeds limit");
            }
            SumSize += Size;
            Snapshot.Entries.push_back({std::move(Relative), Size, IsDir});
        }
        if (!Body.empty() || SumSize != Snapshot.TotalBytes)
        {
            throw ProtocolError("clipboard file metadata size mismatch");
        }
        return Snapshot;
    }

    auto SendRichClipboard(ControlChannel& Wire, const ClipboardSnapshot& Snapshot,
        std::chrono::milliseconds Wait)
        -> asio::awaitable<void>
    {
        if (Snapshot.Kind == ClipboardPayloadKind::Text || Snapshot.Kind == ClipboardPayloadKind::ImagePng)
        {
            std::size_t Offset = 0;
            while (Offset < Snapshot.InlineData.size())
            {
                const auto Count = std::min(RichChunkBytes, Snapshot.InlineData.size() - Offset);
                Bytes Chunk(Snapshot.InlineData.begin() + static_cast<std::ptrdiff_t>(Offset),
                    Snapshot.InlineData.begin() + static_cast<std::ptrdiff_t>(Offset + Count));
                co_await Wire.Write(Kind::ClipboardChunk, std::move(Chunk), Wait);
                Offset += Count;
            }
        }
        else if (Snapshot.Kind == ClipboardPayloadKind::Files)
        {
            std::size_t SourceIndex = 0;
            Bytes Buffer(RichChunkBytes);
            for (const auto& Entry : Snapshot.Entries)
            {
                if (Entry.IsDirectory)
                {
                    continue;
                }
                if (SourceIndex >= Snapshot.SourcePaths.size())
                {
                    throw ProtocolError("missing source file for clipboard sync");
                }
                std::ifstream Input(Snapshot.SourcePaths[SourceIndex++], std::ios::binary);
                if (!Input)
                {
                    throw std::runtime_error("could not read clipboard file");
                }
                std::uint64_t Remaining = Entry.Size;
                while (Remaining > 0)
                {
                    const auto Want = static_cast<std::size_t>(std::min<std::uint64_t>(RichChunkBytes, Remaining));
                    Input.read(reinterpret_cast<char*>(Buffer.data()), static_cast<std::streamsize>(Want));
                    const auto Got = static_cast<std::size_t>(Input.gcount());
                    if (Got != Want)
                    {
                        throw std::runtime_error("clipboard file changed during transfer");
                    }
                    Bytes Chunk(Buffer.begin(), Buffer.begin() + static_cast<std::ptrdiff_t>(Got));
                    co_await Wire.Write(Kind::ClipboardChunk, std::move(Chunk), Wait);
                    Remaining -= Got;
                }
            }
        }
        Bytes Commit(Snapshot.Hash.begin(), Snapshot.Hash.end());
        co_await Wire.Write(Kind::ClipboardCommit, std::move(Commit), Wait);
    }

    auto ReceiveRichClipboard(ControlChannel& Wire, const ClipboardSnapshot& Meta,
        const std::filesystem::path& StagingRoot, bool InteractiveReadable, void* ClipboardWindow,
        std::chrono::milliseconds Wait, std::function<bool()> MayWriteText)
        -> asio::awaitable<bool>
    {
        if (Meta.Kind == ClipboardPayloadKind::Text || Meta.Kind == ClipboardPayloadKind::ImagePng)
        {
            Bytes Data;
            Data.reserve(static_cast<std::size_t>(Meta.TotalBytes));
            while (Data.size() < Meta.TotalBytes)
            {
                const auto Frame = co_await Wire.Read(Wait);
                if (Frame.Kind != Kind::ClipboardChunk || Frame.Body.empty() ||
                    Data.size() + Frame.Body.size() > Meta.TotalBytes)
                {
                    throw ProtocolError("invalid clipboard chunk");
                }
                Data.insert(Data.end(), Frame.Body.begin(), Frame.Body.end());
            }
            const auto Commit = co_await Wire.Read(Wait);
            if (Commit.Kind != Kind::ClipboardCommit || Commit.Body.size() != Meta.Hash.size() ||
                !std::ranges::equal(Commit.Body, Meta.Hash))
            {
                throw ProtocolError("invalid clipboard commit");
            }
            if (Meta.Kind == ClipboardPayloadKind::Text && MayWriteText && !MayWriteText())
            {
                co_return false;
            }
            const auto Result = Meta.Kind == ClipboardPayloadKind::Text
                ? WriteTextClipboardFull(ClipboardWindow, Data, false)
                : WriteImageClipboardPng(ClipboardWindow, Data);
            co_return Result == ClipboardResult::Success;
        }

        if (Meta.Kind == ClipboardPayloadKind::Files)
        {
            const auto BatchDir = PrepareClipboardStagingDirectory(StagingRoot, InteractiveReadable);
            struct BatchDirGuard
            {
                std::filesystem::path Dir;
                bool Armed = true;
                ~BatchDirGuard() noexcept
                {
                    if (!Armed || Dir.empty())
                        return;
                    std::error_code CleanupError;
                    std::filesystem::remove_all(Dir, CleanupError);
                }
            } StagingGuard{BatchDir, true};
            std::error_code Error;
            std::vector<std::filesystem::path> TopPaths;
            std::set<std::string> TopNames;

            // 先创建全部显式目录与文件父目录，并收集顶层路径供 CF_HDROP 粘贴。
            for (const auto& Entry : Meta.Entries)
            {
                const auto Top = std::string(TopLevelSegment(Entry.RelativePath));
                if (TopNames.insert(Top).second)
                {
                    TopPaths.push_back(BatchDir / Wide(Top));
                }
                const auto Target = RelativeToPath(BatchDir, Entry.RelativePath);
                if (Entry.IsDirectory)
                {
                    std::filesystem::create_directories(Target, Error);
                }
                else
                {
                    std::filesystem::create_directories(Target.parent_path(), Error);
                }
                if (Error)
                {
                    co_return false;
                }
            }

            // 按清单顺序流式落盘每个常规文件。
            Bytes Pending;
            std::size_t PendingOffset = 0;
            for (const auto& Entry : Meta.Entries)
            {
                if (Entry.IsDirectory)
                {
                    continue;
                }
                const auto Target = RelativeToPath(BatchDir, Entry.RelativePath);
                std::ofstream Output(Target, std::ios::binary | std::ios::trunc);
                if (!Output)
                {
                    co_return false;
                }
                std::uint64_t Remaining = Entry.Size;
                while (Remaining > 0)
                {
                    if (PendingOffset >= Pending.size())
                    {
                        const auto Frame = co_await Wire.Read(Wait);
                        if (Frame.Kind != Kind::ClipboardChunk || Frame.Body.empty())
                        {
                            Output.close();
                            throw ProtocolError("invalid clipboard file chunk");
                        }
                        Pending = std::move(Frame.Body);
                        PendingOffset = 0;
                    }
                    const auto Available = Pending.size() - PendingOffset;
                    const auto Take = static_cast<std::size_t>(std::min<std::uint64_t>(Available, Remaining));
                    Output.write(reinterpret_cast<const char*>(Pending.data() + PendingOffset),
                        static_cast<std::streamsize>(Take));
                    if (!Output)
                    {
                        Output.close();
                        co_return false;
                    }
                    PendingOffset += Take;
                    Remaining -= Take;
                }
                Output.flush();
                Output.close();
            }
            if (PendingOffset != Pending.size())
            {
                throw ProtocolError("unexpected trailing clipboard file bytes");
            }
            const auto Commit = co_await Wire.Read(Wait);
            if (Commit.Kind != Kind::ClipboardCommit || Commit.Body.size() != Meta.Hash.size() ||
                !std::ranges::equal(Commit.Body, Meta.Hash))
            {
                throw ProtocolError("invalid clipboard file commit");
            }
            const auto Written = WriteFilesClipboard(ClipboardWindow, TopPaths);
            if (Written != ClipboardResult::Success)
            {
                co_return false;
            }
            StagingGuard.Armed = false;
            co_return true;
        }
        co_return false;
    }

} // namespace lr::windows
