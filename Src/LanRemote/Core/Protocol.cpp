#include <LanRemote/Core/Protocol.hpp>
#include <LanRemote/Core/Detail/ProtocolInternal.hpp>
#include <LanRemote/Core/Detail/WireCodec.hpp>

#include <algorithm>
#include <charconv>
#include <utility>

namespace lr
{
    namespace
    {
        /** @brief 给定首字节，返回 UTF-8 字符应占的字节数。 */
        auto Utf8Length(std::uint8_t Lead)
            -> unsigned
        {
            if (Lead < 0x80)
            {
                return 1;
            }
            if (Lead < 0xe0)
            {
                return 2;
            }
            if (Lead < 0xf0)
            {
                return 3;
            }
            return 4;
        }

        /** @brief 检查基础连接请求的尺寸和帧率（兼容移动端 2K/4K/竖屏与 90/120/144Hz 高刷屏协商）。 */
        auto IsBasicRequestSize(const VideoConfig& Video)
            -> bool
        {
            if (Video.Codec == VideoCodec::Av1)
            {
                return detail::IsEightK(Video.MaxWidth, Video.MaxHeight, Video.Fps) && !Video.Software;
            }
            const auto Pixels = std::uint64_t{Video.MaxWidth} * Video.MaxHeight;
            return Video.MaxWidth >= 320 && Video.MaxWidth <= 3840 && Video.MaxHeight >= 180 &&
                   Video.MaxHeight <= 3840 && Pixels <= 3840ull * 2160ull && Video.Fps >= 15 &&
                   Video.Fps <= 144;
        }

        /** @brief 检查基础连接应答的尺寸和帧率。 */
        auto IsBasicAcceptedSize(const Accepted& Value, VideoCodec Codec)
            -> bool
        {
            if (Codec == VideoCodec::Av1)
            {
                return detail::IsEightK(Value.Width, Value.Height, Value.Fps);
            }
            const auto Pixels = std::uint64_t{Value.Width} * Value.Height;
            return Value.Width >= 2 && Value.Width <= 3840 && Value.Height >= 2 && Value.Height <= 3840 &&
                   Pixels <= 3840ull * 2160ull && Value.Width % 2 == 0 && Value.Height % 2 == 0 &&
                   Value.Fps >= 15 && Value.Fps <= 144;
        }

        /** @brief 校验基础视频协商配置。 */
        auto ValidateVideo(const VideoConfig& Video)
            -> void
        {
            const bool IsValidBitrate = Video.Kbps >= 500 && Video.Kbps <= detail::CodecLimit(Video.Codec);
            const bool IsValidJitter = Video.JitterMs >= 10 && Video.JitterMs <= 300;
            if (!IsBasicRequestSize(Video) || !IsValidBitrate || !IsValidJitter)
            {
                throw ProtocolError("invalid video configuration");
            }
        }

        /** @brief 按编码器格式写入基础协商码率字段。 */
        auto WriteBitrate(detail::WireWriter& Writer, unsigned Kbps, VideoCodec Codec)
            -> void
        {
            if (Codec != VideoCodec::H264)
            {
                Writer.WriteU32(Kbps * 1000u);
            }
            else
            {
                Writer.WriteU16(Kbps);
            }
        }

        /** @brief 按编码器格式读取基础协商码率字段。 */
        auto ReadBitrate(detail::WireReader& Reader, VideoCodec Codec)
            -> unsigned
        {
            if (Codec == VideoCodec::H264)
            {
                return Reader.ReadU16();
            }
            const auto Bps = Reader.ReadU32();
            if (Bps % 1000)
            {
                throw ProtocolError("invalid AV1 bitrate units");
            }
            return Bps / 1000u;
        }

        /** @brief 检查采集源的尺寸和刷新率是否可用协议字段表示。 */
        auto IsValidSource(const SourceCapabilities& Source)
            -> bool
        {
            return Source.Width >= 64 && Source.Height >= 64 && Source.Width <= 16384 &&
                   Source.Height <= 16384 && Source.Refresh <= 1000;
        }
    } // namespace

    auto IPv4::Parse(std::string_view Text)
        -> std::optional<IPv4>
    {
        IPv4 Result;
        for (int Index = 0; Index < 4; ++Index)
        {
            std::optional Part{Text};
            if (Index < 3)
            {
                Part = detail::TakeField(Text, '.');
            }
            if (!Part)
            {
                return {};
            }
            auto Value = detail::ParseUnsigned<unsigned>(*Part);
            if (!Value || *Value > 255)
            {
                return {};
            }
            Result.Value = (Result.Value << 8) | *Value;
        }
        return Result;
    }

    auto IPv4::Str() const
        -> std::string
    {
        return std::to_string(Value >> 24) + "." + std::to_string((Value >> 16) & 255) + "." +
               std::to_string((Value >> 8) & 255) + "." + std::to_string(Value & 255);
    }

    auto IPv4::IsLocalRange() const
        -> bool
    {
        // RFC 1918 (10/8, 172.16/12, 192.168/16), RFC 3927 (169.254/16) 与 RFC 6598 CGNAT (100.64/10, Tailscale/NetBird 组网直连)。
        return (Value >> 24) == 10 || (Value >> 20) == 0xAC1 || (Value >> 16) == 0xC0A8 ||
               (Value >> 16) == 0xA9FE || (Value >> 22) == 0x191;
    }

    auto IPv4::IsPublicUnicast() const
        -> bool
    {
        const auto First = Value >> 24;
        const auto Prefix = Value >> 8;
        return First > 0 && First < 224 && First != 127 && !IsLocalRange() && (Value >> 22) != 0x191 &&
               (Value >> 17) != 0x6309 && Prefix != 0xc00000 && Prefix != 0xc00002 && Prefix != 0xc05863 &&
               Prefix != 0xc63364 && Prefix != 0xcb0071;
    }

    auto IPv4::SharesPrefix(IPv4 Other, unsigned Bits) const
        -> bool
    {
        return Bits > 0 && Bits <= 32 && ((Value ^ Other.Value) >> (32 - Bits)) == 0;
    }

    auto Hex(const Digest& Value)
        -> std::string
    {
        constexpr std::string_view Alphabet = "0123456789abcdef";
        std::string Result;
        Result.reserve(Value.size() * 2);
        for (auto Octet : Value)
        {
            Result.push_back(Alphabet[Octet >> 4]);
            Result.push_back(Alphabet[Octet & 15]);
        }
        return Result;
    }

    auto Unhex(std::string_view Value)
        -> std::optional<Digest>
    {
        Digest Result{};
        if (Value.size() != 2 * Result.size())
        {
            return {};
        }
        for (auto& Octet : Result)
        {
            unsigned Decoded = 0;
            const auto Parsed = std::from_chars(Value.data(), Value.data() + 2, Decoded, 16);
            if (Parsed.ec != std::errc{} || Parsed.ptr != Value.data() + 2)
            {
                return {};
            }
            Octet = static_cast<std::uint8_t>(Decoded);
            Value.remove_prefix(2);
        }
        return Result;
    }

    auto EncodeHeader(Kind Kind, std::size_t Size)
        -> std::array<std::uint8_t, HeaderSize>
    {
        if (Size > MaxMessage)
        {
            throw ProtocolError("message too large");
        }
        return {'L', 'R', 1, static_cast<std::uint8_t>(Kind), static_cast<std::uint8_t>(Size >> 24),
            static_cast<std::uint8_t>(Size >> 16), static_cast<std::uint8_t>(Size >> 8),
            static_cast<std::uint8_t>(Size)};
    }

    auto Encode(const Message& Message)
        -> Bytes
    {
        const auto Header = EncodeHeader(Message.Kind, Message.Body.size());
        Bytes Packet;
        Packet.reserve(Header.size() + Message.Body.size());
        Packet.insert(Packet.end(), Header.begin(), Header.end());
        Packet.insert(Packet.end(), Message.Body.begin(), Message.Body.end());
        return Packet;
    }

    auto FrameDecoder::Feed(std::span<const std::uint8_t> Chunk)
        -> std::vector<Message>
    {
        if (Chunk.size() > MaxMessage * 4)
        {
            throw ProtocolError("input chunk too large");
        }
        Storage_.insert(Storage_.end(), Chunk.begin(), Chunk.end());
        std::vector<Message> Messages;
        // 按游标消费，整批只移动一次未完成的尾部。异常时也要提交已消费的前缀。
        auto Pending = std::span<const std::uint8_t>(Storage_);
        const auto Commit = [&]
        {
            Storage_.erase(Storage_.begin(), Storage_.end() - static_cast<std::ptrdiff_t>(Pending.size()));
        };
        try
        {
            while (Pending.size() >= HeaderSize)
            {
                const auto [MessageKind, Size] = DecodeHeader(Pending.first<HeaderSize>());
                if (Pending.size() < HeaderSize + Size)
                {
                    break;
                }
                const auto Body = Pending.subspan(HeaderSize, Size);
                Messages.push_back({MessageKind, Bytes(Body.begin(), Body.end())});
                Pending = Pending.subspan(HeaderSize + Size);
            }
        }
        catch (...)
        {
            Commit();
            throw;
        }
        Commit();
        return Messages;
    }

    auto DecodeHeader(std::span<const std::uint8_t, HeaderSize> Header)
        -> std::pair<Kind, std::size_t>
    {
        detail::WireReader Reader(Header);
        if (Reader.ReadU8() != 'L' || Reader.ReadU8() != 'R' || Reader.ReadU8() != 1)
        {
            throw ProtocolError("invalid protocol version");
        }
        const auto Type = Reader.ReadU8();
        const auto Size = Reader.ReadU32();
        if (Type < static_cast<unsigned>(Kind::Pair) ||
            Type > static_cast<unsigned>(Kind::StreamPerfControl) || Size > MaxMessage)
        {
            throw ProtocolError("invalid message header");
        }
        return {static_cast<Kind>(Type), Size};
    }

    auto MakeConnect(const ConnectRequest& Request)
        -> Bytes
    {
        ValidateVideo(Request.Quality);
        detail::WireWriter Writer;
        const auto& Video = Request.Quality;
        Writer.WriteU16(Video.MaxWidth);
        Writer.WriteU16(Video.MaxHeight);
        Writer.WriteU8(Video.Fps);
        WriteBitrate(Writer, Video.Kbps, Video.Codec);
        Writer.WriteU16(Video.JitterMs);
        Writer.WriteU8(Video.Software);
        Writer.WriteU8(Request.Resume.has_value());
        if (Request.Resume)
        {
            Writer.WriteDigest(*Request.Resume);
        }
        return std::move(Writer).Finish();
    }

    auto ReadConnect(std::span<const std::uint8_t> Body, VideoCodec Codec)
        -> ConnectRequest
    {
        detail::WireReader Reader(Body);
        ConnectRequest Request{{Reader.ReadU16(), Reader.ReadU16(), Reader.ReadU8(),
                                   ReadBitrate(Reader, Codec), Reader.ReadU16(), Reader.ReadFlag(), Codec},
            {}};
        if (Reader.ReadFlag())
        {
            Request.Resume = Reader.ReadDigest();
        }
        Reader.Finish();
        ValidateVideo(Request.Quality);
        return Request;
    }

    auto MakeAccepted(const Accepted& Accepted, VideoCodec Codec)
        -> Bytes
    {
        detail::WireWriter Writer;
        Writer.WriteU16(Accepted.Width);
        Writer.WriteU16(Accepted.Height);
        Writer.WriteU8(Accepted.Fps);
        WriteBitrate(Writer, Accepted.Kbps, Codec);
        Writer.WriteDigest(Accepted.Resume);
        Writer.WriteName(Accepted.Encoder);
        return std::move(Writer).Finish();
    }

    auto ReadAccepted(std::span<const std::uint8_t> Body, VideoCodec Codec)
        -> Accepted
    {
        detail::WireReader Reader(Body);
        Accepted Value{Reader.ReadU16(), Reader.ReadU16(), Reader.ReadU8(), ReadBitrate(Reader, Codec),
            Reader.ReadDigest(), Reader.ReadName()};
        Reader.Finish();
        const bool IsValidBitrate = Value.Kbps >= 500 && Value.Kbps <= detail::CodecLimit(Codec);
        if (!IsBasicAcceptedSize(Value, Codec) || !IsValidBitrate)
        {
            throw ProtocolError("invalid negotiated video");
        }
        return Value;
    }

    auto MakeSourceCapabilities(const SourceCapabilities& Source, bool NativeSession)
        -> Bytes
    {
        if (!IsValidSource(Source))
        {
            throw ProtocolError("invalid display source capabilities");
        }
        detail::WireWriter Writer;
        Writer.WriteU16(Source.Width);
        Writer.WriteU16(Source.Height);
        Writer.WriteU16(Source.Refresh);
        Writer.WriteU8(
            detail::FlagBits(Source.Av1, 1u) | detail::FlagBits(NativeSession && Source.NativeH264, 2u));
        return std::move(Writer).Finish();
    }

    auto ReadSourceCapabilities(std::span<const std::uint8_t> Body, bool NativeSession)
        -> SourceCapabilities
    {
        detail::WireReader Reader(Body);
        SourceCapabilities Source{Reader.ReadU16(), Reader.ReadU16(), Reader.ReadU16()};
        const auto Flags = Reader.ReadU8();
        Reader.Finish();
        const unsigned MaxFlags = 1u | detail::FlagBits(NativeSession, 2u);
        if (!IsValidSource(Source) || Flags > MaxFlags)
        {
            throw ProtocolError("invalid display source capabilities");
        }
        Source.Av1 = (Flags & 1u) != 0;
        Source.NativeH264 = (Flags & 2u) != 0;
        return Source;
    }

    auto ValidClipboardText(std::span<const std::uint8_t> Text)
        -> bool
    {
        if (Text.empty() || Text.size() > MaxClipboardBytes)
        {
            return false;
        }
        while (!Text.empty())
        {
            const auto Lead = Text.front();
            if (Lead == 0 || (Lead >= 0x80 && Lead < 0xc2) || Lead >= 0xf5)
            {
                return false;
            }
            const auto Length = Utf8Length(Lead);
            if (Text.size() < Length)
            {
                return false;
            }
            const auto Part = Text.first(Length);
            if (Length > 1 && std::ranges::any_of(Part.subspan(1),
                                  [](std::uint8_t Value)
                                  {
                                      return (Value & 0xc0) != 0x80;
                                  }))
            {
                return false;
            }
            if (Length > 2 && ((Lead == 0xe0 && Part[1] < 0xa0) || (Lead == 0xed && Part[1] >= 0xa0) ||
                                  (Lead == 0xf0 && Part[1] < 0x90) || (Lead == 0xf4 && Part[1] >= 0x90)))
            {
                return false;
            }
            Text = Text.subspan(Length);
        }
        return true;
    }

    auto CanTransition(Phase From, Phase To)
        -> bool
    {
        if (From == To || To == Phase::Disconnected)
        {
            return true;
        }
        switch (From)
        {
        case Phase::Disconnected:
            return To == Phase::Authenticating;
        case Phase::Authenticating:
            return To == Phase::Confirmation || To == Phase::Negotiating || To == Phase::Reconnecting;
        case Phase::Confirmation:
            return To == Phase::Negotiating || To == Phase::Reconnecting;
        case Phase::Negotiating:
            return To == Phase::Streaming || To == Phase::Reconnecting;
        case Phase::Streaming:
            return To == Phase::Reconnecting;
        case Phase::Reconnecting:
            return To == Phase::Authenticating || To == Phase::Negotiating;
        }
        return false;
    }

    auto ToBytes(std::string_view Value)
        -> Bytes
    {
        return {Value.begin(), Value.end()};
    }

    auto String(std::span<const std::uint8_t> Value)
        -> std::string
    {
        return {Value.begin(), Value.end()};
    }

    auto CleanName(std::string_view Name)
        -> std::string
    {
        std::string Result;
        for (std::size_t Index = 0; Index < Name.size();)
        {
            auto First = static_cast<unsigned char>(Name[Index]);
            const auto Length = Utf8Length(First);
            if (First < 32 || First == 127 || (First >= 0x80 && First < 0xC2) || First > 0xF4 ||
                Index + Length > Name.size())
            {
                ++Index;
                continue;
            }
            unsigned Codepoint = First;
            if (Length > 1)
            {
                Codepoint &= 0x7fu >> Length;
            }
            bool Valid = true;
            for (unsigned Offset = 1; Offset < Length; ++Offset)
            {
                const auto Continuation = static_cast<unsigned char>(Name[Index + Offset]);
                Valid = Valid && (Continuation & 0xC0) == 0x80;
                Codepoint = (Codepoint << 6) | (Continuation & 0x3F);
            }
            if (!Valid)
            {
                ++Index;
                continue;
            }
            const auto Part = Name.substr(Index, Length);
            Index += Length;
            if ((Length == 2 && Codepoint < 0xA0) || (Length == 3 && Codepoint < 0x800) ||
                (Length == 4 && Codepoint < 0x10000) || Codepoint > 0x10ffff ||
                (Codepoint >= 0xD800 && Codepoint <= 0xDFFF) ||
                (Codepoint >= 0x2028 && Codepoint <= 0x202E) || (Codepoint >= 0x2066 && Codepoint <= 0x2069))
            {
                continue;
            }
            if (Result.size() + Length > 96)
            {
                break;
            }
            Result += Part;
        }
        if (Result.find_first_not_of(' ') == std::string::npos)
        {
            return "Windows";
        }
        return Result;
    }
} // namespace lr
