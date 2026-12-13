#include <LanRemote/Core/Protocol.hpp>

#include <algorithm>
#include <charconv>
#include <limits>
#include <utility>

namespace lr
{
    namespace
    {
        constexpr std::array<std::uint8_t, 4> DatedPairTag{'L', 'R', 'P', 1};

        /** @brief 解析无前导零且完整匹配的十进制字段。 */
        template<class Integer>
        auto ParseUnsigned(std::string_view Text)
            -> std::optional<Integer>
        {
            Integer Value{};
            if (Text.empty() || (Text.size() > 1 && Text.front() == '0'))
            {
                return {};
            }
            const auto Result = std::from_chars(Text.data(), Text.data() + Text.size(), Value);
            if (Result.ec != std::errc{} || Result.ptr != Text.data() + Text.size())
            {
                return {};
            }
            return Value;
        }

        /** @brief 取出分隔符前的字段并推进输入视图。 */
        auto TakeField(std::string_view& Text, char Delimiter)
            -> std::optional<std::string_view>
        {
            const auto Index = Text.find(Delimiter);
            if (Index == Text.npos)
            {
                return {};
            }
            auto Result = Text.substr(0, Index);
            Text.remove_prefix(Index + 1);
            return Result;
        }

        /** @brief 依次写入大端协议字段并持有编码缓冲。 */
        class WireWriter
        {
        public:
            /** @brief 追加字段的低八位。 */
            auto WriteU8(unsigned Value)
                -> void
            {
                Data_.push_back(static_cast<std::uint8_t>(Value));
            }

            /** @brief 按大端顺序追加字段的低十六位。 */
            auto WriteU16(unsigned Value)
                -> void
            {
                WriteU8(Value >> 8);
                WriteU8(Value);
            }

            /** @brief 按大端顺序追加三十二位字段。 */
            auto WriteU32(std::uint32_t Value)
                -> void
            {
                WriteU16(Value >> 16);
                WriteU16(Value);
            }

            /** @brief 追加定长的指纹或令牌。 */
            auto WriteDigest(const Digest& Value)
                -> void
            {
                Data_.insert(Data_.end(), Value.begin(), Value.end());
            }

            /** @brief 清洗名称并写入长度和字节。 */
            auto WriteName(std::string_view Value)
                -> void
            {
                auto Bounded = CleanName(Value);
                WriteU8(static_cast<unsigned>(Bounded.size()));
                Data_.insert(Data_.end(), Bounded.begin(), Bounded.end());
            }

            /** @brief 交付已经编码的字节。 */
            auto Finish() &&
                -> Bytes
            {
                return std::move(Data_);
            }

        private:
            /** @brief 按线序写入的字节。 */
            Bytes Data_;
        };

        /** @brief 在调用期间借用消息体，按顺序读取并检查边界。 */
        class WireReader
        {
        public:
            /** @brief 从消息体建立借用视图。 */
            explicit WireReader(std::span<const std::uint8_t> Body) : Data_(Body)
            {
            }

            /** @brief 读取一个无符号字节。 */
            auto ReadU8()
                -> unsigned
            {
                return Take(1)[0];
            }

            /** @brief 按大端顺序读取两个字节。 */
            auto ReadU16()
                -> unsigned
            {
                const auto High = ReadU8();
                return (High << 8) | ReadU8();
            }

            /** @brief 按大端顺序读取四个字节。 */
            auto ReadU32()
                -> std::uint32_t
            {
                const auto High = ReadU16();
                return (High << 16) | ReadU16();
            }

            /** @brief 读取定长的指纹或令牌。 */
            auto ReadDigest()
                -> Digest
            {
                Digest Value{};
                std::ranges::copy(Take(Value.size()), Value.begin());
                return Value;
            }

            /** @brief 读取并验证设备名。 */
            auto ReadName()
                -> std::string
            {
                const auto Count = ReadU8();
                if (Count == 0 || Count > 96)
                {
                    throw ProtocolError("invalid name length");
                }
                auto Result = String(Take(Count));
                if (CleanName(Result) != Result)
                {
                    throw ProtocolError("invalid name");
                }
                return Result;
            }

            /** @brief 读取严格为零或一的标志。 */
            auto ReadFlag()
                -> bool
            {
                auto Value = ReadU8();
                if (Value > 1)
                {
                    throw ProtocolError("invalid flag");
                }
                return Value != 0;
            }

            /** @brief 确认全部输入字节已消费。 */
            auto Finish()
                -> void
            {
                if (!Data_.empty())
                {
                    throw ProtocolError("trailing payload");
                }
            }

        private:
            /** @brief 借用并消耗指定数量的输入字节。 */
            auto Take(std::size_t Count)
                -> std::span<const std::uint8_t>
            {
                if (Count > Data_.size())
                {
                    throw ProtocolError("truncated payload");
                }
                auto Result = Data_.first(Count);
                Data_ = Data_.subspan(Count);
                return Result;
            }

            /** @brief 尚未读取的消息体。 */
            std::span<const std::uint8_t> Data_;
        };

        auto IsEightK(unsigned Width, unsigned Height, unsigned Fps)
            -> bool
        {
            return Width == 7680 && Height == 4320 && (Fps == 30 || Fps == 60 || Fps == 120);
        }

        /** @brief 查询当前编码格式允许的码率上限。 */
        auto CodecLimit(VideoCodec Codec)
            -> unsigned
        {
            if (Codec == VideoCodec::Av1)
            {
                return Av1MaxKbps;
            }
            if (Codec == VideoCodec::Hevc)
            {
                return HevcMaxKbps;
            }
            return MaxVideoKbps;
        }

        /** @brief 检查基础连接请求的尺寸和帧率（兼容移动端 2K/4K/竖屏与 90/120/144Hz 高刷屏协商）。 */
        auto IsBasicRequestSize(const VideoConfig& Video)
            -> bool
        {
            if (Video.Codec == VideoCodec::Av1)
            {
                return IsEightK(Video.MaxWidth, Video.MaxHeight, Video.Fps) && !Video.Software;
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
                return IsEightK(Value.Width, Value.Height, Value.Fps);
            }
            const auto Pixels = std::uint64_t{Value.Width} * Value.Height;
            return Value.Width >= 2 && Value.Width <= 3840 && Value.Height >= 2 && Value.Height <= 3840 &&
                   Pixels <= 3840ull * 2160ull && Value.Width % 2 == 0 && Value.Height % 2 == 0 &&
                   Value.Fps >= 15 && Value.Fps <= 144;
        }

        auto ValidateVideo(const VideoConfig& Video)
            -> void
        {
            const bool IsValidBitrate = Video.Kbps >= 500 && Video.Kbps <= CodecLimit(Video.Codec);
            const bool IsValidJitter = Video.JitterMs >= 10 && Video.JitterMs <= 300;
            if (!IsBasicRequestSize(Video) || !IsValidBitrate || !IsValidJitter)
            {
                throw ProtocolError("invalid video configuration");
            }
        }

        auto WriteBitrate(WireWriter& Writer, unsigned Kbps, VideoCodec Codec)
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

        auto ReadBitrate(WireReader& Reader, VideoCodec Codec)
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

        auto IsSupportedVideoSize(unsigned Width, unsigned Height, unsigned Fps, VideoCodec Codec)
            -> bool
        {
            if (Width < 64 || Height < 64 || Width % 2 || Height % 2 || Fps < 15)
            {
                return false;
            }
            const auto Pixels = std::uint64_t{Width} * Height;
            if (Codec == VideoCodec::H264)
            {
                return Width <= 3840 && Height <= 3840 && Pixels <= 3840u * 2160u && Fps <= 144 &&
                       (Pixels <= 2560u * 1440u || Fps <= 60);
            }
            return (Codec == VideoCodec::Av1 || Codec == VideoCodec::Hevc) && Width <= 7680 &&
                   Height <= 7680 && Pixels <= 7680u * 4320u && Fps <= 240 &&
                   (Pixels < 7680u * 4320u || Fps <= 120) && Pixels * Fps <= 4278190080ull;
        }

        auto ReadAdvancedKbps(WireReader& Reader)
            -> unsigned
        {
            const auto Bps = Reader.ReadU32();
            if (Bps % 1000)
            {
                throw ProtocolError("invalid bitrate units");
            }
            return Bps / 1000u;
        }

        /** @brief 仅在功能启用时返回对应的协议掩码。 */
        auto FlagBits(bool Enabled, unsigned Mask)
            -> unsigned
        {
            if (Enabled)
            {
                return Mask;
            }
            return 0;
        }

        /** @brief 写入协商和显示清单共用的显示模式字段。 */
        auto WriteDisplayMode(WireWriter& Writer, const DisplayMode& Mode, bool IncludeVirtual)
            -> void
        {
            Writer.WriteU16(Mode.Id);
            Writer.WriteU16(Mode.Width);
            Writer.WriteU16(Mode.Height);
            Writer.WriteU16(Mode.Refresh);
            Writer.WriteU8(FlagBits(Mode.Primary, 1u) | FlagBits(Mode.Hdr, 2u) |
                           FlagBits(IncludeVirtual && Mode.IsVirtual, 4u));
        }

        /** @brief 读取显示模式，按载荷类型核对有效标志位。 */
        auto ReadDisplayMode(WireReader& Reader, bool IncludeVirtual)
            -> DisplayMode
        {
            DisplayMode Mode{Reader.ReadU16(), Reader.ReadU16(), Reader.ReadU16(), Reader.ReadU16()};
            const auto Flags = Reader.ReadU8();
            const auto MaxFlags = 3u | FlagBits(IncludeVirtual, 4u);
            if (Flags > MaxFlags)
            {
                throw ProtocolError("unknown display flags");
            }
            Mode.Primary = (Flags & 1u) != 0;
            Mode.Hdr = (Flags & 2u) != 0;
            Mode.IsVirtual = (Flags & 4u) != 0;
            return Mode;
        }

        /** @brief 返回高级协商的载荷版本；启用 4:4:4 真彩或环境档位时使用向后兼容的扩展版本号。 */
        auto AdvancedVersion(bool Workspace, bool ExtendedProfile = false)
            -> unsigned
        {
            return 1u + FlagBits(Workspace, 1u) + FlagBits(ExtendedProfile, 2u);
        }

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

        /** @brief 检查采集源的尺寸和刷新率是否可用协议字段表示。 */
        auto IsValidSource(const SourceCapabilities& Source)
            -> bool
        {
            return Source.Width >= 64 && Source.Height >= 64 && Source.Width <= 16384 &&
                   Source.Height <= 16384 && Source.Refresh <= 1000;
        }

        auto ValidateAdvanced(const ConnectRequest& Request)
            -> void
        {
            const auto& Video = Request.Quality;
            if (!IsSupportedVideoSize(Video.MaxWidth, Video.MaxHeight, Video.Fps, Video.Codec) ||
                Video.Kbps < 500 || Video.Kbps > CodecLimit(Video.Codec) ||
                Video.NetworkKbps > MaxNetworkKbps ||
                (Video.NetworkKbps && (Video.NetworkKbps < 1000 || Video.Kbps > Video.NetworkKbps)) ||
                Video.JitterMs > 300 || Video.Color > VideoColor::Automatic ||
                Video.Chroma > VideoChroma::Yuv444 || Video.Profile > StreamProfile::WeakNetwork ||
                (Video.Codec == VideoCodec::H264 && Video.Color != VideoColor::Sdr) ||
                (Video.Codec == VideoCodec::Av1 &&
                    (Video.Software || Video.Chroma == VideoChroma::Yuv444)) ||
                (Video.Codec == VideoCodec::Hevc && Video.Software) ||
                Request.Route > MediaRoute::TurnTls ||
                (Request.Display &&
                    (!Request.ListDisplays || Video.VirtualDisplay || Request.Display > 65535)))
            {
                throw ProtocolError("invalid advanced video configuration");
            }
        }

        auto ValidateDisplayModes(std::span<const DisplayMode> Modes)
            -> void
        {
            if (Modes.size() > MaxSessionDisplays)
            {
                throw ProtocolError("too many display modes");
            }
            for (auto Item = Modes.begin(); Item != Modes.end(); ++Item)
            {
                if (!Item->Id || Item->Id > 65535 || !Item->Width || Item->Width > 65535 || !Item->Height ||
                    Item->Height > 65535 || Item->Refresh > 1000 ||
                    std::ranges::find(Modes.begin(), Item, Item->Id, &DisplayMode::Id) != Item)
                {
                    throw ProtocolError("invalid display mode");
                }
            }
        }

        auto ValidateDisplayCommand(const DisplayCommand& Command)
            -> void
        {
            if (Command.Action > DisplayAction::Remove)
            {
                throw ProtocolError("unknown display action");
            }
            if (Command.Action == DisplayAction::Create)
            {
                if (Command.Width < 180 || Command.Height < 180 ||
                    std::max(Command.Width, Command.Height) < 320 || Command.Width > 7680 ||
                    Command.Height > 7680 || Command.Width % 2 || Command.Height % 2 ||
                    std::uint64_t{Command.Width} * Command.Height > 7680u * 4320u ||
                    Command.Refresh < 15 || Command.Refresh > 240)
                {
                    throw ProtocolError("invalid virtual extension mode");
                }
            }
            else if (Command.Width || Command.Height || Command.Refresh)
            {
                throw ProtocolError("unexpected virtual extension mode");
            }
        }

        auto ValidateDisplayInventory(const DisplayInventory& Inventory)
            -> void
        {
            ValidateDisplayModes(Inventory.Modes);
            if (Inventory.Status > DisplayStatus::DriverUnavailable)
            {
                throw ProtocolError("unknown display result");
            }
            if (!Inventory.OwnedId)
            {
                return;
            }
            const auto Owned = std::ranges::find(Inventory.Modes, Inventory.OwnedId, &DisplayMode::Id);
            if (Owned == Inventory.Modes.end() || !Owned->IsVirtual || Owned->Primary)
            {
                throw ProtocolError("invalid owned virtual display");
            }
        }

        auto ValidateAdvancedAccepted(const Accepted& Value, VideoCodec Codec)
            -> void
        {
            if (!IsSupportedVideoSize(Value.Width, Value.Height, Value.Fps, Codec) || Value.Kbps < 500 ||
                Value.EncoderLimitKbps < Value.Kbps || Value.EncoderLimitKbps > CodecLimit(Codec) ||
                Value.Color > VideoColor::Hdr10 || Value.Chroma > VideoChroma::Yuv444 ||
                (Codec == VideoCodec::H264 && Value.Color != VideoColor::Sdr) ||
                (Codec == VideoCodec::Av1 && Value.Chroma == VideoChroma::Yuv444) ||
                (Value.ToneMapped && Value.Color != VideoColor::Sdr))
            {
                throw ProtocolError("invalid negotiated advanced video");
            }
            const auto& Displays = Value.Displays;
            if (Displays.empty() != (Value.Display == 0) || Displays.size() > MaxSessionDisplays ||
                (Value.Display &&
                    std::ranges::find(Displays, Value.Display, &DisplayMode::Id) == Displays.end()))
            {
                throw ProtocolError("invalid display selection");
            }
            ValidateDisplayModes(Displays);
        }

        auto ValidateVideoFormat(const VideoFormat& Format, VideoCodec Codec)
            -> void
        {
            if (!IsSupportedVideoSize(Format.Width, Format.Height, Format.Fps, Codec) || Format.Kbps < 500 ||
                Format.Kbps > CodecLimit(Codec))
            {
                throw ProtocolError("invalid live video format");
            }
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
                Part = TakeField(Text, '.');
            }
            if (!Part)
            {
                return {};
            }
            auto Value = ParseUnsigned<unsigned>(*Part);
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
        return (Value >> 24) == 10 || (Value >> 20) == 0xAC1 || (Value >> 16) == 0xC0A8 ||
               (Value >> 16) == 0xA9FE;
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

    auto PairCode::Str() const
        -> std::string
    {
        std::string_view Prefix = "LR1:";
        if (HubCertificate)
        {
            Prefix = "LR2:";
        }
        auto Code = std::string(Prefix) + Address.Ip.Str() + ":" + std::to_string(Address.Port) + ":" +
                    Hex(Fingerprint) + ":";
        if (HubCertificate)
        {
            Code += Hex(*HubCertificate);
            Code += ':';
        }
        Code += Hex(Token);
        return Code;
    }

    auto PairCode::Parse(std::string_view Code)
        -> std::optional<PairCode>
    {
        const bool ViaHub = Code.starts_with("LR2:");
        std::size_t MaxCodeBytes = 160;
        if (ViaHub)
        {
            MaxCodeBytes = 240;
        }
        if (Code.size() > MaxCodeBytes || (!ViaHub && !Code.starts_with("LR1:")))
        {
            return {};
        }
        Code.remove_prefix(4);
        const auto Address = TakeField(Code, ':');
        const auto Port = TakeField(Code, ':');
        const auto Fingerprint = TakeField(Code, ':');
        if (!Address || !Port || !Fingerprint)
        {
            return {};
        }
        auto Ip = IPv4::Parse(*Address);
        const auto PortNumber = ParseUnsigned<std::uint16_t>(*Port);
        auto Id = Unhex(*Fingerprint);
        std::optional<Digest> Hub;
        if (ViaHub)
        {
            const auto Value = TakeField(Code, ':');
            if (!Value || !(Hub = Unhex(*Value)))
            {
                return {};
            }
        }
        auto Token = Unhex(Code);
        if (!Ip || !PortNumber || *PortNumber == 0 || !Id || !Token)
        {
            return {};
        }
        return PairCode{{*Ip, *PortNumber}, *Id, *Token, Hub};
    }

    auto RelayConnectionCode::Parse(std::string_view Code)
        -> std::optional<RelayConnectionCode>
    {
        const auto Start = Code.find_first_not_of(" \t\r\n");
        if (Start == Code.npos)
        {
            return {};
        }
        Code = Code.substr(Start, Code.find_last_not_of(" \t\r\n") - Start + 1);
        const auto Version = TakeField(Code, ':');
        if (!Version || (*Version != "LRH1" && *Version != "LRH2") || Code.size() > 160)
        {
            return {};
        }
        const auto AddressText = TakeField(Code, ':');
        const auto PortText = TakeField(Code, ':');
        if (!AddressText || !PortText)
        {
            return {};
        }
        const auto Ip = IPv4::Parse(*AddressText);
        const auto Port = ParseUnsigned<std::uint16_t>(*PortText);
        if (!Ip || !Port || !*Port)
        {
            return {};
        }
        if (*Version == "LRH1")
        {
            const auto Pin = Unhex(Code);
            if (Pin)
            {
                return RelayConnectionCode{{*Ip, *Port}, *Pin, {}};
            }
            return {};
        }
        const auto PinText = TakeField(Code, ':');
        if (!PinText)
        {
            return {};
        }
        const auto Pin = Unhex(*PinText);
        const auto Invite = Unhex(Code);
        if (!Pin || !Invite)
        {
            return {};
        }
        return RelayConnectionCode{{*Ip, *Port}, *Pin, Invite};
    }

    auto DatedPairToken(Digest Random, std::chrono::sys_seconds Deadline)
        -> Digest
    {
        const auto Seconds = Deadline.time_since_epoch().count();
        if (Seconds < 0 || Seconds > std::numeric_limits<std::uint32_t>::max())
        {
            return Random;
        }
        std::ranges::copy(DatedPairTag, Random.begin());
        for (unsigned Index = 0; Index < 4; ++Index)
        {
            Random[4 + Index] = static_cast<std::uint8_t>(Seconds >> (24 - Index * 8));
        }
        // 保留其余 192 个随机位。旧端仍把完整 32 字节当作不透明数据。
        return Random;
    }

    auto PairTokenDeadline(const Digest& Token)
        -> std::optional<std::chrono::sys_seconds>
    {
        if (!std::ranges::equal(DatedPairTag, std::span(Token).first<4>()))
        {
            return {};
        }
        std::uint32_t Seconds = 0;
        for (const auto Byte : std::span(Token).subspan<4, 4>())
        {
            Seconds = Seconds << 8 | Byte;
        }
        return std::chrono::sys_seconds(std::chrono::seconds(Seconds));
    }

    auto PairingWindow::Open(Digest NewToken, Clock::time_point Deadline, bool Reusable)
        -> void
    {
        Token_ = NewToken;
        Expiry_ = Deadline;
        Reusable_ = Reusable;
    }

    auto PairingWindow::Close()
        -> void
    {
        Token_.reset();
        Reusable_ = false;
    }

    auto PairingWindow::Active(Clock::time_point Now) const
        -> bool
    {
        return Token_ && (Expiry_ == Clock::time_point::max() || Now < Expiry_);
    }

    auto PairingWindow::Consume(const Digest& Candidate, Clock::time_point Now)
        -> bool
    {
        if (!Active(Now))
        {
            return false;
        }
        unsigned Different = 0;
        for (std::size_t Index = 0; Index < Candidate.size(); ++Index)
        {
            Different |= (*Token_)[Index] ^ Candidate[Index];
        }
        if (Different != 0)
        {
            return false;
        }
        if (!Reusable_)
        {
            Close();
        }
        return true;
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
        while (Storage_.size() >= HeaderSize)
        {
            const auto Header = std::span<const std::uint8_t, HeaderSize>(Storage_.data(), HeaderSize);
            const auto [MessageKind, Size] = DecodeHeader(Header);
            if (Size > MaxMessage)
            {
                throw ProtocolError("message too large");
            }
            if (Storage_.size() < HeaderSize + Size)
            {
                break;
            }
            auto Body = Storage_.begin() + static_cast<std::ptrdiff_t>(HeaderSize);
            Messages.push_back({MessageKind, Bytes(Body, Body + Size)});
            Storage_.erase(Storage_.begin(), Body + static_cast<std::ptrdiff_t>(Size));
        }
        return Messages;
    }

    auto DecodeHeader(std::span<const std::uint8_t, HeaderSize> Header)
        -> std::pair<Kind, std::size_t>
    {
        WireReader Reader(Header);
        if (Reader.ReadU8() != 'L' || Reader.ReadU8() != 'R' || Reader.ReadU8() != 1)
        {
            throw ProtocolError("invalid protocol version");
        }
        const auto Type = Reader.ReadU8();
        const auto Size = Reader.ReadU32();
        if (Type < static_cast<unsigned>(Kind::Pair) ||
            Type > static_cast<unsigned>(Kind::DisplayStreamRate) || Size > MaxMessage)
        {
            throw ProtocolError("invalid message header");
        }
        return {static_cast<Kind>(Type), Size};
    }

    auto MakePairRequest(std::string_view Name, const Digest& Token)
        -> Bytes
    {
        WireWriter Writer;
        Writer.WriteName(Name);
        Writer.WriteDigest(Token);
        return std::move(Writer).Finish();
    }

    auto ReadPairRequest(std::span<const std::uint8_t> Body)
        -> std::pair<std::string, Digest>
    {
        WireReader Reader(Body);
        auto Name = Reader.ReadName();
        auto Token = Reader.ReadDigest();
        Reader.Finish();
        return {std::move(Name), Token};
    }

    auto MakePaired(std::string_view Name, std::uint16_t Port)
        -> Bytes
    {
        WireWriter Writer;
        Writer.WriteName(Name);
        Writer.WriteU16(Port);
        return std::move(Writer).Finish();
    }

    auto ReadPaired(std::span<const std::uint8_t> Body)
        -> std::pair<std::string, std::uint16_t>
    {
        WireReader Reader(Body);
        auto Name = Reader.ReadName();
        auto Port = static_cast<std::uint16_t>(Reader.ReadU16());
        Reader.Finish();
        if (Port == 0)
        {
            throw ProtocolError("invalid control port");
        }
        return {std::move(Name), Port};
    }

    auto VideoBitrateLimit(const VideoConfig& Video)
        -> unsigned
    {
        const auto Limit = CodecLimit(Video.Codec);
        if (!Video.NetworkKbps)
        {
            return Limit;
        }
        const auto Budget = static_cast<unsigned>(std::uint64_t{Video.NetworkKbps} * 4 / 5);
        return std::min(Limit, Budget);
    }

    auto VideoForWire(VideoConfig Video)
        -> VideoConfig
    {
        if (Video.Kbps > MaxRequestedVideoKbps)
        {
            throw ProtocolError("invalid requested video bitrate");
        }
        Video.Kbps = std::min(Video.Kbps, VideoBitrateLimit(Video));
        return Video;
    }

    auto MakeConnect(const ConnectRequest& Request)
        -> Bytes
    {
        ValidateVideo(Request.Quality);
        WireWriter Writer;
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
        WireReader Reader(Body);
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
        WireWriter Writer;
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
        WireReader Reader(Body);
        Accepted Value{Reader.ReadU16(), Reader.ReadU16(), Reader.ReadU8(), ReadBitrate(Reader, Codec),
            Reader.ReadDigest(), Reader.ReadName()};
        Reader.Finish();
        const bool IsValidBitrate = Value.Kbps >= 500 && Value.Kbps <= CodecLimit(Codec);
        if (!IsBasicAcceptedSize(Value, Codec) || !IsValidBitrate)
        {
            throw ProtocolError("invalid negotiated video");
        }
        return Value;
    }

    auto UsesAdvancedVideo(const VideoConfig& Video)
        -> bool
    {
        const bool HasAdvancedSettings = Video.NetworkKbps || Video.VirtualDisplay ||
                                         Video.Color != VideoColor::Sdr ||
                                         Video.Codec == VideoCodec::Hevc ||
                                         Video.Chroma != VideoChroma::Yuv420 ||
                                         Video.Profile != StreamProfile::Auto;
        if (HasAdvancedSettings)
        {
            return true;
        }
        if (Video.Codec == VideoCodec::Av1)
        {
            return !IsEightK(Video.MaxWidth, Video.MaxHeight, Video.Fps);
        }
        return Video.MaxWidth > 1920 || Video.MaxHeight > 1080;
    }

    auto MakeAdvancedConnect(const ConnectRequest& Request, bool Workspace)
        -> Bytes
    {
        ValidateAdvanced(Request);
        const auto& Video = Request.Quality;
        const bool ExtendedProfile =
            Video.Chroma != VideoChroma::Yuv420 || Video.Profile != StreamProfile::Auto;
        WireWriter Writer;
        Writer.WriteU8(AdvancedVersion(Workspace, ExtendedProfile));
        Writer.WriteU8(static_cast<unsigned>(Request.Route));
        Writer.WriteU8(static_cast<unsigned>(Video.Codec));
        Writer.WriteU8(static_cast<unsigned>(Video.Color));
        Writer.WriteU16(Video.MaxWidth);
        Writer.WriteU16(Video.MaxHeight);
        Writer.WriteU8(Video.Fps);
        Writer.WriteU32(Video.Kbps * 1000u);
        Writer.WriteU32(Video.NetworkKbps * 1000u);
        Writer.WriteU16(Video.JitterMs);
        Writer.WriteU8(Video.Software);
        Writer.WriteU8(Video.VirtualDisplay);
        Writer.WriteU8(Request.HdrSink);
        Writer.WriteU8(Request.Resume.has_value());
        if (Request.Resume)
        {
            Writer.WriteDigest(*Request.Resume);
        }
        if (Workspace)
        {
            Writer.WriteU8(FlagBits(Request.Clipboard, 1u) | FlagBits(Request.Audio, 2u) |
                           FlagBits(Request.ListDisplays, 4u) | FlagBits(Request.Files, 8u));
            if (Request.ListDisplays)
            {
                Writer.WriteU16(Request.Display);
            }
        }
        else if (Request.Display)
        {
            throw ProtocolError("display selection requires a workspace session");
        }
        if (ExtendedProfile)
        {
            Writer.WriteU8(static_cast<unsigned>(Video.Chroma) |
                           (static_cast<unsigned>(Video.Profile) << 2));
        }
        return std::move(Writer).Finish();
    }

    auto ReadAdvancedConnect(std::span<const std::uint8_t> Body, bool Workspace)
        -> ConnectRequest
    {
        WireReader Reader(Body);
        const auto Version = Reader.ReadU8();
        const bool Legacy = Version == AdvancedVersion(Workspace, false);
        const bool ExtendedProfile = Version == AdvancedVersion(Workspace, true);
        if (!Legacy && !ExtendedProfile)
        {
            throw ProtocolError("unknown advanced request version");
        }
        ConnectRequest Request;
        Request.Route = static_cast<MediaRoute>(Reader.ReadU8());
        auto& Video = Request.Quality;
        Video.Codec = static_cast<VideoCodec>(Reader.ReadU8());
        Video.Color = static_cast<VideoColor>(Reader.ReadU8());
        Video.MaxWidth = Reader.ReadU16();
        Video.MaxHeight = Reader.ReadU16();
        Video.Fps = Reader.ReadU8();
        Video.Kbps = ReadAdvancedKbps(Reader);
        Video.NetworkKbps = ReadAdvancedKbps(Reader);
        Video.JitterMs = Reader.ReadU16();
        Video.Software = Reader.ReadFlag();
        Video.VirtualDisplay = Reader.ReadFlag();
        Request.HdrSink = Reader.ReadFlag();
        if (Reader.ReadFlag())
        {
            Request.Resume = Reader.ReadDigest();
        }
        if (Workspace)
        {
            const auto Flags = Reader.ReadU8();
            if (Flags > 15)
            {
                throw ProtocolError("unknown workspace features");
            }
            Request.Clipboard = (Flags & 1) != 0;
            Request.Audio = (Flags & 2) != 0;
            Request.ListDisplays = (Flags & 4) != 0;
            Request.Files = (Flags & 8) != 0;
            if (Request.ListDisplays)
            {
                Request.Display = Reader.ReadU16();
            }
        }
        if (ExtendedProfile)
        {
            const auto Packed = Reader.ReadU8();
            if ((Packed & ~0x1Fu) != 0)
            {
                throw ProtocolError("unknown chroma or stream profile flags");
            }
            Video.Chroma = static_cast<VideoChroma>(Packed & 0x03u);
            Video.Profile = static_cast<StreamProfile>((Packed >> 2) & 0x07u);
        }
        Reader.Finish();
        ValidateAdvanced(Request);
        return Request;
    }

    auto MakeAdvancedAccepted(const Accepted& Value, VideoCodec Codec, bool Workspace)
        -> Bytes
    {
        ValidateAdvancedAccepted(Value, Codec);
        const bool ExtendedChroma = Value.Chroma != VideoChroma::Yuv420;
        WireWriter Writer;
        Writer.WriteU8(AdvancedVersion(Workspace, ExtendedChroma));
        Writer.WriteU8(static_cast<unsigned>(Value.Color));
        Writer.WriteU8(Value.ToneMapped);
        Writer.WriteU16(Value.Width);
        Writer.WriteU16(Value.Height);
        Writer.WriteU8(Value.Fps);
        Writer.WriteU32(Value.Kbps * 1000u);
        Writer.WriteU32(Value.EncoderLimitKbps * 1000u);
        Writer.WriteDigest(Value.Resume);
        Writer.WriteName(Value.Encoder);
        if (Workspace)
        {
            Writer.WriteU8(FlagBits(Value.Clipboard, 1u) | FlagBits(Value.Audio, 2u) |
                           FlagBits(Value.Display != 0, 4u) | FlagBits(Value.Files, 8u));
            if (Value.Display)
            {
                Writer.WriteU16(Value.Display);
                Writer.WriteU8(static_cast<unsigned>(Value.Displays.size()));
                for (const auto& Screen : Value.Displays)
                {
                    WriteDisplayMode(Writer, Screen, false);
                }
            }
        }
        if (ExtendedChroma)
        {
            Writer.WriteU8(static_cast<unsigned>(Value.Chroma));
        }
        return std::move(Writer).Finish();
    }

    auto ReadAdvancedAccepted(std::span<const std::uint8_t> Body, VideoCodec Codec, bool Workspace)
        -> Accepted
    {
        WireReader Reader(Body);
        const auto Version = Reader.ReadU8();
        const bool Legacy = Version == AdvancedVersion(Workspace, false);
        const bool ExtendedChroma = Version == AdvancedVersion(Workspace, true);
        if (!Legacy && !ExtendedChroma)
        {
            throw ProtocolError("unknown advanced response version");
        }
        const auto Color = static_cast<VideoColor>(Reader.ReadU8());
        const auto ToneMapped = Reader.ReadFlag();
        Accepted Value{Reader.ReadU16(), Reader.ReadU16(), Reader.ReadU8(), ReadAdvancedKbps(Reader), {}, {}};
        Value.EncoderLimitKbps = ReadAdvancedKbps(Reader);
        Value.Resume = Reader.ReadDigest();
        Value.Encoder = Reader.ReadName();
        Value.Color = Color;
        Value.ToneMapped = ToneMapped;
        if (Workspace)
        {
            const auto Flags = Reader.ReadU8();
            if (Flags > 15)
            {
                throw ProtocolError("unknown workspace features");
            }
            Value.Clipboard = (Flags & 1) != 0;
            Value.Audio = (Flags & 2) != 0;
            Value.Files = (Flags & 8) != 0;
            if (Flags & 4)
            {
                Value.Display = Reader.ReadU16();
                const auto Count = Reader.ReadU8();
                if (!Value.Display || !Count || Count > MaxSessionDisplays)
                {
                    throw ProtocolError("invalid display list length");
                }
                for (unsigned Index = 0; Index < Count; ++Index)
                {
                    Value.Displays.push_back(ReadDisplayMode(Reader, false));
                }
            }
        }
        if (ExtendedChroma)
        {
            Value.Chroma = static_cast<VideoChroma>(Reader.ReadU8());
        }
        Reader.Finish();
        ValidateAdvancedAccepted(Value, Codec);
        return Value;
    }

    auto MakeVideoFormat(const VideoFormat& Format, VideoCodec Codec)
        -> Bytes
    {
        ValidateVideoFormat(Format, Codec);
        WireWriter Writer;
        Writer.WriteU16(Format.Width);
        Writer.WriteU16(Format.Height);
        Writer.WriteU8(Format.Fps);
        Writer.WriteU32(Format.Kbps * 1000u);
        return std::move(Writer).Finish();
    }

    auto ReadVideoFormat(std::span<const std::uint8_t> Body, VideoCodec Codec)
        -> VideoFormat
    {
        WireReader Reader(Body);
        VideoFormat Format{Reader.ReadU16(), Reader.ReadU16(), Reader.ReadU8(), ReadAdvancedKbps(Reader)};
        Reader.Finish();
        ValidateVideoFormat(Format, Codec);
        return Format;
    }

    auto MakeSourceCapabilities(const SourceCapabilities& Source, bool NativeSession)
        -> Bytes
    {
        if (!IsValidSource(Source))
        {
            throw ProtocolError("invalid display source capabilities");
        }
        WireWriter Writer;
        Writer.WriteU16(Source.Width);
        Writer.WriteU16(Source.Height);
        Writer.WriteU16(Source.Refresh);
        Writer.WriteU8(FlagBits(Source.Av1, 1u) | FlagBits(NativeSession && Source.NativeH264, 2u));
        return std::move(Writer).Finish();
    }

    auto ReadSourceCapabilities(std::span<const std::uint8_t> Body, bool NativeSession)
        -> SourceCapabilities
    {
        WireReader Reader(Body);
        SourceCapabilities Source{Reader.ReadU16(), Reader.ReadU16(), Reader.ReadU16()};
        const auto Flags = Reader.ReadU8();
        Reader.Finish();
        const unsigned MaxFlags = 1u | FlagBits(NativeSession, 2u);
        if (!IsValidSource(Source) || Flags > MaxFlags)
        {
            throw ProtocolError("invalid display source capabilities");
        }
        Source.Av1 = (Flags & 1u) != 0;
        Source.NativeH264 = (Flags & 2u) != 0;
        return Source;
    }

    auto MakeDisplayId(unsigned Id)
        -> Bytes
    {
        if (!Id || Id > 65535)
        {
            throw ProtocolError("invalid display ID");
        }
        WireWriter Writer;
        Writer.WriteU16(Id);
        return std::move(Writer).Finish();
    }

    auto ReadDisplayId(std::span<const std::uint8_t> Body)
        -> unsigned
    {
        WireReader Reader(Body);
        const auto Id = Reader.ReadU16();
        Reader.Finish();
        if (!Id)
        {
            throw ProtocolError("invalid display ID");
        }
        return Id;
    }

    static auto IsValidScreenSize(ScreenSize Size)
        -> bool
    {
        return (!Size.Width && !Size.Height) ||
               (Size.Width >= 64 && Size.Width <= 16384 && Size.Height >= 64 && Size.Height <= 16384);
    }

    auto MakeScreenSize(ScreenSize Size)
        -> Bytes
    {
        if (!IsValidScreenSize(Size))
        {
            throw ProtocolError("invalid screen size");
        }
        WireWriter Writer;
        Writer.WriteU16(Size.Width);
        Writer.WriteU16(Size.Height);
        return std::move(Writer).Finish();
    }

    auto ReadScreenSize(std::span<const std::uint8_t> Body)
        -> ScreenSize
    {
        WireReader Reader(Body);
        const ScreenSize Size{Reader.ReadU16(), Reader.ReadU16()};
        Reader.Finish();
        if (!IsValidScreenSize(Size))
        {
            throw ProtocolError("invalid screen size");
        }
        return Size;
    }

    auto MakeScreenModes(const ScreenModes& Modes)
        -> Bytes
    {
        if (!Modes.Original.Width || !IsValidScreenSize(Modes.Original) || Modes.Sizes.size() > 64)
        {
            throw ProtocolError("invalid screen mode list");
        }
        WireWriter Writer;
        Writer.WriteU16(Modes.Original.Width);
        Writer.WriteU16(Modes.Original.Height);
        Writer.WriteU8(static_cast<unsigned>(Modes.Sizes.size()));
        for (const auto Size : Modes.Sizes)
        {
            if (!Size.Width || !IsValidScreenSize(Size))
            {
                throw ProtocolError("invalid screen mode");
            }
            Writer.WriteU16(Size.Width);
            Writer.WriteU16(Size.Height);
        }
        return std::move(Writer).Finish();
    }

    auto ReadScreenModes(std::span<const std::uint8_t> Body)
        -> ScreenModes
    {
        WireReader Reader(Body);
        ScreenModes Modes{{Reader.ReadU16(), Reader.ReadU16()}, {}};
        const auto Count = Reader.ReadU8();
        if (!Modes.Original.Width || !IsValidScreenSize(Modes.Original) || Count > 64)
        {
            throw ProtocolError("invalid screen mode list");
        }
        for (unsigned Index = 0; Index < Count; ++Index)
        {
            const ScreenSize Size{Reader.ReadU16(), Reader.ReadU16()};
            if (!Size.Width || !IsValidScreenSize(Size))
            {
                throw ProtocolError("invalid screen mode");
            }
            Modes.Sizes.push_back(Size);
        }
        Reader.Finish();
        return Modes;
    }

    auto MakeScreenScales(const ScreenScales& Scales)
        -> Bytes
    {
        if (Scales.Values.size() > 16 ||
            std::ranges::find(Scales.Values, Scales.Current) == Scales.Values.end() ||
            std::ranges::find(Scales.Values, Scales.Recommended) == Scales.Values.end())
        {
            throw ProtocolError("invalid screen scale list");
        }
        WireWriter Writer;
        Writer.WriteU16(Scales.Current);
        Writer.WriteU16(Scales.Recommended);
        Writer.WriteU8(static_cast<unsigned>(Scales.Values.size()));
        for (const auto Value : Scales.Values)
        {
            if (Value < 100 || Value > 500)
            {
                throw ProtocolError("invalid screen scale");
            }
            Writer.WriteU16(Value);
        }
        return std::move(Writer).Finish();
    }

    auto ReadScreenScales(std::span<const std::uint8_t> Body)
        -> ScreenScales
    {
        WireReader Reader(Body);
        ScreenScales Scales{Reader.ReadU16(), Reader.ReadU16(), {}};
        const auto Count = Reader.ReadU8();
        if (!Count || Count > 16)
        {
            throw ProtocolError("invalid screen scale count");
        }
        for (unsigned Index = 0; Index < Count; ++Index)
        {
            Scales.Values.push_back(Reader.ReadU16());
        }
        Reader.Finish();
        (void)MakeScreenScales(Scales);
        return Scales;
    }

    auto MakeDisplayCommand(const DisplayCommand& Command)
        -> Bytes
    {
        ValidateDisplayCommand(Command);
        WireWriter Writer;
        Writer.WriteU8(static_cast<unsigned>(Command.Action));
        if (Command.Action == DisplayAction::Create)
        {
            Writer.WriteU16(Command.Width);
            Writer.WriteU16(Command.Height);
            Writer.WriteU8(Command.Refresh);
        }
        return std::move(Writer).Finish();
    }

    auto ReadDisplayCommand(std::span<const std::uint8_t> Body)
        -> DisplayCommand
    {
        WireReader Reader(Body);
        DisplayCommand Command{static_cast<DisplayAction>(Reader.ReadU8())};
        if (Command.Action == DisplayAction::Create)
        {
            Command.Width = Reader.ReadU16();
            Command.Height = Reader.ReadU16();
            Command.Refresh = Reader.ReadU8();
        }
        Reader.Finish();
        ValidateDisplayCommand(Command);
        return Command;
    }

    auto MakeDisplayInventory(const DisplayInventory& Inventory)
        -> Bytes
    {
        ValidateDisplayInventory(Inventory);
        WireWriter Writer;
        Writer.WriteU8(static_cast<unsigned>(Inventory.Status));
        Writer.WriteU16(Inventory.OwnedId);
        Writer.WriteU8(static_cast<unsigned>(Inventory.Modes.size()));
        for (const auto& Mode : Inventory.Modes)
        {
            WriteDisplayMode(Writer, Mode, true);
        }
        return std::move(Writer).Finish();
    }

    auto ReadDisplayInventory(std::span<const std::uint8_t> Body)
        -> DisplayInventory
    {
        WireReader Reader(Body);
        DisplayInventory Inventory{static_cast<DisplayStatus>(Reader.ReadU8()), Reader.ReadU16(), {}};
        const auto Count = Reader.ReadU8();
        if (Count > MaxSessionDisplays)
        {
            throw ProtocolError("too many display modes");
        }
        for (unsigned Index = 0; Index < Count; ++Index)
        {
            Inventory.Modes.push_back(ReadDisplayMode(Reader, true));
        }
        Reader.Finish();
        ValidateDisplayInventory(Inventory);
        return Inventory;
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

    auto AdaptiveTargetKbps(unsigned Current, unsigned AvailableBps, unsigned Limit)
        -> unsigned
    {
        if (Limit < 500)
        {
            return 0;
        }
        Current = std::clamp(Current, 500u, Limit);
        if (!AvailableBps)
        {
            return Current;
        }
        const auto Target = std::clamp(AvailableBps / 1250u, 500u, Limit);
        return std::min(Target, Current + std::max(250u, Current / 8u));
    }

    auto EncodePeers(std::span<const Peer> Peers)
        -> Bytes
    {
        if (Peers.size() > 128)
        {
            throw ProtocolError("too many trusted devices");
        }
        WireWriter Writer;
        const bool Hubs = std::ranges::any_of(Peers,
            [](const Peer& Entry)
            {
                return Entry.HubCertificate.has_value();
            });
        Writer.WriteU8(1u + FlagBits(Hubs, 1u));
        Writer.WriteU8(static_cast<unsigned>(Peers.size()));
        for (const auto& Peer : Peers)
        {
            Writer.WriteDigest(Peer.Fingerprint);
            Writer.WriteName(Peer.Name);
            Writer.WriteU32(Peer.Address.Ip.Value);
            Writer.WriteU16(Peer.Address.Port);
            Writer.WriteU8(Peer.Direct);
            if (Hubs)
            {
                Writer.WriteU8(Peer.HubCertificate.has_value());
                if (Peer.HubCertificate)
                {
                    Writer.WriteDigest(*Peer.HubCertificate);
                }
            }
        }
        return std::move(Writer).Finish();
    }

    auto DecodePeers(std::span<const std::uint8_t> Storage)
        -> std::vector<Peer>
    {
        WireReader Reader(Storage);
        const auto Version = Reader.ReadU8();
        if (Version != 1 && Version != 2)
        {
            throw ProtocolError("unknown trust store version");
        }
        auto Count = Reader.ReadU8();
        if (Count > 128)
        {
            throw ProtocolError("too many trusted devices");
        }
        std::vector<Peer> Peers;
        Peers.reserve(Count);
        for (unsigned Index = 0; Index < Count; ++Index)
        {
            Peer Peer{Reader.ReadDigest(), Reader.ReadName(),
                {{Reader.ReadU32()}, static_cast<std::uint16_t>(Reader.ReadU16())}, Reader.ReadFlag()};
            if (Version == 2 && Reader.ReadFlag())
            {
                Peer.HubCertificate = Reader.ReadDigest();
            }
            if (!Peer.Address.Port ||
                std::ranges::find(Peers, Peer.Fingerprint, &Peer::Fingerprint) != Peers.end())
            {
                throw ProtocolError("invalid trust record");
            }
            Peers.push_back(std::move(Peer));
        }
        Reader.Finish();
        return Peers;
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
