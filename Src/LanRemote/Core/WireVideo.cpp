#include <LanRemote/Core/WireVideo.hpp>
#include <LanRemote/Core/Detail/ProtocolInternal.hpp>
#include <LanRemote/Core/Detail/WireCodec.hpp>

#include <algorithm>
#include <utility>

namespace lr
{
    namespace
    {
        /** @brief 检查指定视频编码器的尺寸和帧率是否在高级协商支持范围内。 */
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

        /** @brief 读取高级协商中以 bps 存储的码率字段并转换为 kbps。 */
        auto ReadAdvancedKbps(detail::WireReader& Reader)
            -> unsigned
        {
            const auto Bps = Reader.ReadU32();
            if (Bps % 1000)
            {
                throw ProtocolError("invalid bitrate units");
            }
            return Bps / 1000u;
        }

        /** @brief 写入协商和显示清单共用的显示模式字段。 */
        auto WriteDisplayMode(detail::WireWriter& Writer, const DisplayMode& Mode, bool IncludeVirtual)
            -> void
        {
            Writer.WriteU16(Mode.Id);
            Writer.WriteU16(Mode.Width);
            Writer.WriteU16(Mode.Height);
            Writer.WriteU16(Mode.Refresh);
            Writer.WriteU8(detail::FlagBits(Mode.Primary, 1u) | detail::FlagBits(Mode.Hdr, 2u) |
                           detail::FlagBits(IncludeVirtual && Mode.IsVirtual, 4u));
        }

        /** @brief 读取显示模式，按载荷类型核对有效标志位。 */
        auto ReadDisplayMode(detail::WireReader& Reader, bool IncludeVirtual)
            -> DisplayMode
        {
            DisplayMode Mode{Reader.ReadU16(), Reader.ReadU16(), Reader.ReadU16(), Reader.ReadU16()};
            const auto Flags = Reader.ReadU8();
            const auto MaxFlags = 3u | detail::FlagBits(IncludeVirtual, 4u);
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
            return 1u + detail::FlagBits(Workspace, 1u) + detail::FlagBits(ExtendedProfile, 2u);
        }

        /** @brief 校验高级连接请求的视频和显示参数。 */
        auto ValidateAdvanced(const ConnectRequest& Request)
            -> void
        {
            const auto& Video = Request.Quality;
            if (!IsSupportedVideoSize(Video.MaxWidth, Video.MaxHeight, Video.Fps, Video.Codec) ||
                Video.Kbps < 500 || Video.Kbps > detail::CodecLimit(Video.Codec) ||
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

        /** @brief 校验显示模式列表的长度、唯一性和范围。 */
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

        /** @brief 校验虚拟显示控制命令字段。 */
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
                    Command.Refresh < 15 || Command.Refresh > 240 || Command.TargetId != 0)
                {
                    throw ProtocolError("invalid virtual extension mode");
                }
            }
            else if (Command.Width || Command.Height || Command.Refresh ||
                (Command.Action != DisplayAction::Remove && Command.TargetId != 0) ||
                Command.TargetId > 65535)
            {
                throw ProtocolError("unexpected virtual extension mode");
            }
        }

        /** @brief 校验虚拟显示清单与当前所有权记录。 */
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

        /** @brief 校验高级连接应答的视频与显示目标参数。 */
        auto ValidateAdvancedAccepted(const Accepted& Value, VideoCodec Codec)
            -> void
        {
            if (!IsSupportedVideoSize(Value.Width, Value.Height, Value.Fps, Codec) || Value.Kbps < 500 ||
                Value.EncoderLimitKbps < Value.Kbps || Value.EncoderLimitKbps > detail::CodecLimit(Codec) ||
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

        /** @brief 校验实时视频切换格式。 */
        auto ValidateVideoFormat(const VideoFormat& Format, VideoCodec Codec)
            -> void
        {
            if (!IsSupportedVideoSize(Format.Width, Format.Height, Format.Fps, Codec) || Format.Kbps < 500 ||
                Format.Kbps > detail::CodecLimit(Codec))
            {
                throw ProtocolError("invalid live video format");
            }
        }

        /** @brief 校验屏幕尺寸是否为空恢复值或协议允许的像素范围。 */
        auto IsValidScreenSize(ScreenSize Size)
            -> bool
        {
            return (!Size.Width && !Size.Height) ||
                   (Size.Width >= 64 && Size.Width <= 16384 && Size.Height >= 64 && Size.Height <= 16384);
        }
    } // namespace

    auto VideoBitrateLimit(const VideoConfig& Video)
        -> unsigned
    {
        const auto Limit = detail::CodecLimit(Video.Codec);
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
            return !detail::IsEightK(Video.MaxWidth, Video.MaxHeight, Video.Fps);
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
        detail::WireWriter Writer;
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
            Writer.WriteU8(detail::FlagBits(Request.Clipboard, 1u) | detail::FlagBits(Request.Audio, 2u) |
                           detail::FlagBits(Request.ListDisplays, 4u) | detail::FlagBits(Request.Files, 8u));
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
        detail::WireReader Reader(Body);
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
        detail::WireWriter Writer;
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
            Writer.WriteU8(detail::FlagBits(Value.Clipboard, 1u) | detail::FlagBits(Value.Audio, 2u) |
                           detail::FlagBits(Value.Display != 0, 4u) | detail::FlagBits(Value.Files, 8u));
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
        detail::WireReader Reader(Body);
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
        detail::WireWriter Writer;
        Writer.WriteU16(Format.Width);
        Writer.WriteU16(Format.Height);
        Writer.WriteU8(Format.Fps);
        Writer.WriteU32(Format.Kbps * 1000u);
        return std::move(Writer).Finish();
    }

    auto ReadVideoFormat(std::span<const std::uint8_t> Body, VideoCodec Codec)
        -> VideoFormat
    {
        detail::WireReader Reader(Body);
        VideoFormat Format{Reader.ReadU16(), Reader.ReadU16(), Reader.ReadU8(), ReadAdvancedKbps(Reader)};
        Reader.Finish();
        ValidateVideoFormat(Format, Codec);
        return Format;
    }

    auto MakeDisplayId(unsigned Id)
        -> Bytes
    {
        if (!Id || Id > 65535)
        {
            throw ProtocolError("invalid display ID");
        }
        detail::WireWriter Writer;
        Writer.WriteU16(Id);
        return std::move(Writer).Finish();
    }

    auto ReadDisplayId(std::span<const std::uint8_t> Body)
        -> unsigned
    {
        detail::WireReader Reader(Body);
        const auto Id = Reader.ReadU16();
        Reader.Finish();
        if (!Id)
        {
            throw ProtocolError("invalid display ID");
        }
        return Id;
    }

    auto MakeScreenSize(ScreenSize Size)
        -> Bytes
    {
        if (!IsValidScreenSize(Size))
        {
            throw ProtocolError("invalid screen size");
        }
        detail::WireWriter Writer;
        Writer.WriteU16(Size.Width);
        Writer.WriteU16(Size.Height);
        return std::move(Writer).Finish();
    }

    auto ReadScreenSize(std::span<const std::uint8_t> Body)
        -> ScreenSize
    {
        detail::WireReader Reader(Body);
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
        detail::WireWriter Writer;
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
        detail::WireReader Reader(Body);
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
        detail::WireWriter Writer;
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
        detail::WireReader Reader(Body);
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
        detail::WireWriter Writer;
        Writer.WriteU8(static_cast<unsigned>(Command.Action));
        if (Command.Action == DisplayAction::Create)
        {
            Writer.WriteU16(Command.Width);
            Writer.WriteU16(Command.Height);
            Writer.WriteU8(Command.Refresh);
        }
        else if (Command.Action == DisplayAction::Remove && Command.TargetId != 0)
        {
            Writer.WriteU16(Command.TargetId);
        }
        return std::move(Writer).Finish();
    }

    auto ReadDisplayCommand(std::span<const std::uint8_t> Body)
        -> DisplayCommand
    {
        detail::WireReader Reader(Body);
        DisplayCommand Command{static_cast<DisplayAction>(Reader.ReadU8())};
        if (Command.Action == DisplayAction::Create)
        {
            Command.Width = Reader.ReadU16();
            Command.Height = Reader.ReadU16();
            Command.Refresh = Reader.ReadU8();
        }
        else if (Command.Action == DisplayAction::Remove && Body.size() >= 3)
        {
            Command.TargetId = Reader.ReadU16();
        }
        Reader.Finish();
        ValidateDisplayCommand(Command);
        return Command;
    }

    auto MakeDisplayInventory(const DisplayInventory& Inventory)
        -> Bytes
    {
        ValidateDisplayInventory(Inventory);
        detail::WireWriter Writer;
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
        detail::WireReader Reader(Body);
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
} // namespace lr
