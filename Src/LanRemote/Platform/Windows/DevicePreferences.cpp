#include <LanRemote/Platform/Windows/DevicePreferences.hpp>
#include <LanRemote/Platform/Windows/Credentials.hpp>

#include <windows.h>

#include <fstream>
#include <iomanip>
#include <sstream>

namespace lr::windows
{

    DevicePreferences LoadDevicePreferences(const std::filesystem::path& Path)
    {
        const auto Plain = LoadUserSettings(Path);
        if (Plain.empty())
            return {};
        if (Plain.size() > 36 * 1024)
            throw ProtocolError("device preferences are too large");
        std::istringstream Stream(String(Plain));
        std::string Version;
        unsigned Count = 0;
        if (!(Stream >> Version >> Count) || Version != "LRDEV1" || Count > 128)
        {
            throw ProtocolError("invalid device preferences");
        }
        DevicePreferences Preferences;
        for (unsigned I = 0; I < Count; ++I)
        {
            std::string Id;
            DevicePreference Entry;
            if (!(Stream >> Id >> Entry.Pinned >> Entry.LastConnected >> std::quoted(Entry.Alias)) ||
                Entry.LastConnected < 0 || (!Entry.Alias.empty() && CleanName(Entry.Alias) != Entry.Alias))
            {
                throw ProtocolError("invalid device preference entry");
            }
            const auto Digest = Unhex(Id);
            if (!Digest || !Preferences.emplace(*Digest, std::move(Entry)).second)
                throw ProtocolError("invalid device identifier");
        }
        Stream >> std::ws;
        if (!Stream.eof())
            throw ProtocolError("trailing device preferences");
        return Preferences;
    }

    void SaveDevicePreferences(const std::filesystem::path& Path, const DevicePreferences& Preferences)
    {
        if (Preferences.size() > 128)
            throw ProtocolError("too many device preferences");
        std::ostringstream Text;
        Text << "LRDEV1 " << Preferences.size() << '\n';
        for (const auto& [Id, Entry] : Preferences)
        {
            Text << Hex(Id) << ' ' << Entry.Pinned << ' ' << Entry.LastConnected << ' '
                 << std::quoted(Entry.Alias.empty() ? std::string{} : CleanName(Entry.Alias)) << '\n';
        }
        SaveUserSettings(Path, ToBytes(Text.str()));
    }

    VideoConfig LoadQuality(const std::filesystem::path& Path, QualityPolicy* Policy)
    {
        std::ifstream File(Path);
        if (Policy)
            *Policy = AutomaticQuality;
        VideoConfig Value;
        std::string Version;
        unsigned Software = 0;
        if (!(File >> Version >> Value.MaxWidth >> Value.MaxHeight >> Value.Fps >> Value.Kbps >>
                Value.JitterMs >> Software) ||
            (Version != "LR1" && Version != "LR2" && Version != "LR3") || Software > 1)
            return AutomaticVideo;
        Value.Software = Software != 0;
        Value.Codec = Version == "LR2" ? VideoCodec::Av1 : VideoCodec::H264;
        try
        {
            if (Version == "LR3")
            {
                unsigned Codec = 0, Color = 0, VirtualDisplay = 0;
                if (!(File >> Codec >> Value.NetworkKbps >> Color >> VirtualDisplay) ||
                    Codec > static_cast<unsigned>(VideoCodec::Hevc) || Color > 2 || VirtualDisplay > 1)
                    return AutomaticVideo;
                Value.Codec = static_cast<VideoCodec>(Codec);
                Value.Color = static_cast<VideoColor>(Color);
                Value.VirtualDisplay = VirtualDisplay != 0;
                MakeAdvancedConnect({VideoForWire(Value), {}});
            }
            else
                MakeConnect({Value, {}});
        }
        catch (const ProtocolError&)
        {
            return AutomaticVideo;
        }
        if (Policy)
        {
            *Policy = {VideoSizeMode::Fixed, false, false, Value.NetworkKbps != 0};
            std::string Tag;
            unsigned SizeMode = 0, Fps = 0, Size = 0, Rate = 0;
            if (File >> Tag >> SizeMode >> Fps >> Size >> Rate &&
                (Tag == "LRP1" || Tag == "LRP2" || Tag == "LRP3") &&
                SizeMode <= static_cast<unsigned>(VideoSizeMode::Source) && Fps <= 1 && Size <= 1 &&
                Rate <= 1)
            {
                *Policy = {static_cast<VideoSizeMode>(SizeMode), Fps != 0, Size != 0, Rate != 0};
                if (Tag == "LRP2" || Tag == "LRP3")
                {
                    unsigned Mode = 0;
                    if (File >> Mode && Mode <= static_cast<unsigned>(QualityMode::Compatibility))
                        Policy->Mode = static_cast<QualityMode>(Mode);
                    if (Tag == "LRP3")
                    {
                        unsigned Follow = 0;
                        if (File >> Follow && Follow <= 1)
                            Policy->FollowRefresh = Follow != 0;
                    }
                    else if (Policy->Mode == QualityMode::Performance && Value.Fps == AutomaticVideo.Fps)
                    {
                        // 升级旧版默认性能预设：默认开启跟随主控屏刷新率（不再锁死 60fps）
                        Policy->FollowRefresh = true;
                    }
                }
                else if (Policy->SizeMode == VideoSizeMode::Source && !Value.Software &&
                    !Value.VirtualDisplay && Value.Codec == VideoCodec::H264 &&
                    Value.MaxWidth == AutomaticVideo.MaxWidth && Value.MaxHeight == AutomaticVideo.MaxHeight)
                {
                    Policy->Mode = QualityMode::Performance;
                    Policy->FollowRefresh = true;
                }
            }
        }
        return Value;
    }

    void SaveQuality(const std::filesystem::path& Path, const VideoConfig& Value, const QualityPolicy* Policy)
    {
        auto Temporary = Path;
        Temporary += L".tmp";
        std::ofstream File(Temporary, std::ios::trunc);
        const bool Extended = UsesAdvancedVideo(Value) || Value.Kbps > VideoBitrateLimit(Value);
        File << (Extended                                ? "LR3 "
                        : Value.Codec == VideoCodec::Av1 ? "LR2 "
                                                         : "LR1 ")
             << Value.MaxWidth << ' ' << Value.MaxHeight << ' ' << Value.Fps << ' ' << Value.Kbps << ' '
             << Value.JitterMs << ' ' << Value.Software;
        if (Extended)
            File << ' ' << static_cast<unsigned>(Value.Codec) << ' ' << Value.NetworkKbps << ' '
                 << static_cast<unsigned>(Value.Color) << ' ' << Value.VirtualDisplay;
        if (Policy)
            File << " LRP3 " << static_cast<unsigned>(Policy->SizeMode) << ' ' << Policy->AdaptFps << ' '
                 << Policy->AdaptSize << ' ' << Policy->AdaptBitrate << ' '
                 << static_cast<unsigned>(Policy->Mode) << ' ' << Policy->FollowRefresh;
        File << '\n';
        File.close();
        if (!File || !MoveFileExW(Temporary.c_str(), Path.c_str(), MOVEFILE_REPLACE_EXISTING))
        {
            throw std::runtime_error("could not save video settings");
        }
    }

} // namespace lr::windows
