#include "WorkspaceValues.hpp"

#include <glib/gstdio.h>

#include <limits>
#include <map>
#include <string_view>
#include <utility>

namespace lanremote
{
    namespace
    {

        void Text(FlValue* Map, const char* Key, const std::string& Value)
        {
            fl_value_set_string_take(Map, Key, fl_value_new_string(Value.c_str()));
        }

        void Number(FlValue* Map, const char* Key, std::int64_t Value)
        {
            fl_value_set_string_take(Map, Key, fl_value_new_int(Value));
        }

        void Flag(FlValue* Map, const char* Key, bool Value)
        {
            fl_value_set_string_take(Map, Key, fl_value_new_bool(Value));
        }

        FlValue* Field(FlValue* Args, const char* Key)
        {
            return Args && fl_value_get_type(Args) == FL_VALUE_TYPE_MAP ? fl_value_lookup_string(Args, Key)
                                                                        : nullptr;
        }

        FlValue* QualityValue(const lr::VideoConfig& Q)
        {
            auto* Map = fl_value_new_map();
            Number(Map, "width", Q.MaxWidth);
            Number(Map, "height", Q.MaxHeight);
            Number(Map, "fps", Q.Fps);
            Number(Map, "maxKbps", Q.NetworkKbps);
            Number(Map, "bitrateKbps", Q.Kbps);
            Number(Map, "jitterMs", Q.JitterMs);
            Text(Map, "codec", "h264");
            Text(Map, "color", "sdr");
            Flag(Map, "software", Q.Software);
            Flag(Map, "virtualDisplay", false);
            return Map;
        }

        void CheckQuality(const lr::VideoConfig& Q)
        {
            if (Q.Codec != lr::VideoCodec::H264 || Q.Color != lr::VideoColor::Sdr || Q.VirtualDisplay)
                throw std::runtime_error("Linux 主控当前支持 H.264、SDR 和 Windows 实体显示器。");
            if (Q.Software && (Q.MaxWidth > 1280 || Q.MaxHeight > 720 || Q.Fps > 30))
                throw std::runtime_error("软件兼容模式最高支持 1280 × 720、30 帧。");
            try
            {
                lr::MakeAdvancedConnect({Q, {}});
            }
            catch (const lr::ProtocolError&)
            {
                throw std::runtime_error("请检查 H.264 分辨率、帧率和码率设置。");
            }
        }

        const char* PhaseName(lr::Phase Value)
        {
            switch (Value)
            {
            case lr::Phase::Authenticating:
                return "authenticating";
            case lr::Phase::Confirmation:
                return "confirmation";
            case lr::Phase::Negotiating:
                return "negotiating";
            case lr::Phase::Streaming:
                return "streaming";
            case lr::Phase::Reconnecting:
                return "reconnecting";
            default:
                return "disconnected";
            }
        }

        const char* StatusCode(std::string_view S)
        {
            auto Has = [S](std::string_view Word) { return S.find(Word) != S.npos; };
            if (S.empty() || S == "disconnected" || S == "device trust revoked" ||
                S == "the other device ended the session")
                return "ok";
            if (S == "paired")
                return "paired";
            if (S.starts_with("waiting for local confirmation"))
                return "pairing-confirmation";
            if (S == "pairing cancelled")
                return "pairing-cancelled";
            if (Has("expired") || Has("advertised deadline"))
                return "pairing-expired";
            if (Has("already used"))
                return "pairing-replayed";
            if (Has("could not be saved") || Has("storage"))
                return "operation";
            if (Has("certificate") || Has("trust") || Has("must be paired"))
                return "trust";
            if (Has("declined") || Has("rejected") || Has("busy"))
                return "authorization";
            if (Has("desktop") || Has("display"))
                return "desktop";
            if (Has("WebRTC") || Has("video") || Has("encoder") || Has("decoder") || Has("GStreamer") ||
                Has("plugin") || Has("pipeline") || Has("input channel"))
                return "media";
            if (Has("on an active LAN") || Has("interface") || Has("connection") || Has("Connection") ||
                Has("timed out") || Has("unreachable") || Has("No route") || Has("End of file"))
                return "network";
            return "operation";
        }

    } // namespace

    auto WorkspaceData::Discover(std::vector<DiscoveredDevice> Found)
        -> void
    {
        Nearby_ = std::move(Found);
        Rows_.reset();
    }

    auto WorkspaceData::Connected(const lr::Digest& Peer, std::int64_t At)
        -> void
    {
        LastConnected_[Peer] = At;
        Rows_.reset();
    }

    auto WorkspaceData::Devices(const lr::viewer::Snapshot& State)
        -> FlValue*
    {
        if (Rows_ && PeerRevision_ == State.PeerRevision)
        {
            return fl_value_ref(Rows_.get());
        }
        g_autoptr(FlValue) List = fl_value_new_list();
        struct Entry
        {
            const DiscoveredDevice* First = nullptr;
            bool Shown = false;
        };
        std::map<lr::Address, Entry> ByAddress;
        for (const auto& Advertised : Nearby_)
            ByAddress.try_emplace(Advertised.Address, Entry{&Advertised});
        for (const auto& Peer : State.Peers)
        {
            auto* Row = fl_value_new_map();
            fl_value_append_take(List, Row);
            Text(Row, "id", lr::Hex(Peer.Fingerprint));
            Text(Row, "name", Peer.Name);
            Text(Row, "address", Peer.Address.Ip.Str());
            auto& Device = ByAddress[Peer.Address];
            Device.Shown = true;
            Text(Row, "system", Device.First ? Device.First->System : "Windows");
            Flag(Row, "trusted", true);
            Flag(Row, "nearby", Device.First != nullptr);
            Flag(Row, "hub", false);
            Flag(Row, "pinned", false);
            Flag(Row, "direct", false);
            const auto It = LastConnected_.find(Peer.Fingerprint);
            Number(Row, "lastConnected", It == LastConnected_.end() ? 0 : It->second);
        }
        for (const auto& Advertised : Nearby_)
        {
            if (std::exchange(ByAddress.at(Advertised.Address).Shown, true))
                continue;
            const auto Address = Advertised.Address.Ip.Str();
            auto* Row = fl_value_new_map();
            fl_value_append_take(List, Row);
            Text(Row, "id", Address);
            Text(Row, "address", Address);
            Text(Row, "name", Advertised.Name);
            Text(Row, "system", Advertised.System);
            Flag(Row, "nearby", true);
            Flag(Row, "trusted", false);
            Flag(Row, "hub", false);
            Flag(Row, "pinned", false);
            Flag(Row, "direct", false);
            Number(Row, "lastConnected", 0);
        }
        Rows_.reset(g_steal_pointer(&List));
        PeerRevision_ = State.PeerRevision;
        return fl_value_ref(Rows_.get());
    }

    FlValue* WorkspaceValue(WorkspaceData& Local, const lr::viewer::Snapshot& State, GtkWindow* Window)
    {
        g_autoptr(FlValue) Map = fl_value_new_map();
        Text(Map, "machine", Local.Machine);
        fl_value_set_string_take(Map, "devices", Local.Devices(State));
        auto* Interfaces = fl_value_new_list();
        fl_value_set_string_take(Map, "interfaces", Interfaces);
        for (auto Address : Local.Interfaces)
            fl_value_append_take(Interfaces, fl_value_new_string(Address.Str().c_str()));
        Text(Map, "interface", Local.Interfaces.empty() ? "" : Local.Interfaces.front().Str());
        Flag(Map, "accepting", false);
        Text(Map, "pairingCode", "");
        Number(Map, "pairingSeconds", 0);
        fl_value_set_string_take(Map, "approval", fl_value_new_null());
        Flag(Map, "active", State.Phase != lr::Phase::Disconnected);
        Flag(Map, "hosting", false);
        Flag(Map, "supportsHosting", false);
        Flag(Map, "supportsHub", false);
        Flag(Map, "supportsDevicePreferences", false);
        Flag(Map, "adding", State.Adding);
        Text(Map, "pairedDevice", State.PairedDevice);
        Text(Map, "phase", PhaseName(State.Phase));
        Text(Map, "session", std::string(PhaseName(State.Phase)) + " · " + State.Peer);
        Number(Map, "generation", static_cast<std::int64_t>(State.Generation));

        std::string Code = StatusCode(State.Status);
        std::string Message = State.Status;
        if (Message.empty())
        {
            if (!Local.Persistent)
            {
                Message = "系统钥匙环不可用，设备身份和配对仅在本次运行有效。";
                Code = "operation";
            }
            else if (!Local.Notice.empty())
            {
                Message = Local.Notice;
                Code = "operation";
            }
        }
        else if (Message.find("revocation could not be saved") != Message.npos)
        {
            Message = "已在本次运行撤销设备，但钥匙环写入失败。重启后请核对信任列表。详情 " + Message;
        }
        else if (Message == "connected but the updated address could not be saved")
        {
            Message = "已连接，但新地址未能保存到钥匙环。";
        }
        Text(Map, "errorCode", Code);
        Text(Map, "status", Message);
        auto* Hub = fl_value_new_map();
        fl_value_set_string_take(Map, "hub", Hub);
        Flag(Hub, "enabled", false);
        Flag(Hub, "online", false);
        Text(Hub, "localPin", Local.LocalPin);
        Text(Hub, "status", "Linux 主控通过局域网 LR1 连接。");

        fl_value_set_string_take(Map, "quality", QualityValue(Local.Quality));
        fl_value_set_string_take(Map, "sessionQuality", QualityValue(Local.SessionQuality));
        Flag(Map, "clipSupported", false);
        Flag(Map, "clipAllowed", false);
        Flag(Map, "fileEnabled", false);
        Flag(Map, "hostAudio", false);
        Flag(Map, "virtualAvailable", false);
        Flag(Map, "virtualDisplay", false);

        GdkRectangle Size{};
        int Scale = 1;
        if (auto* Gdk = Window ? gtk_widget_get_window(GTK_WIDGET(Window)) : nullptr)
        {
            if (auto* Monitor = gdk_display_get_monitor_at_window(gdk_window_get_display(Gdk), Gdk))
            {
                gdk_monitor_get_geometry(Monitor, &Size);
                Scale = gdk_monitor_get_scale_factor(Monitor);
            }
        }
        Number(Map, "viewerWidth", Size.width * Scale);
        Number(Map, "viewerHeight", Size.height * Scale);
        return g_steal_pointer(&Map);
    }

    auto SameWorkspace(FlValue* Previous, FlValue* Next)
        -> bool
    {
        const auto Count = fl_value_get_length(Next);
        if (Count != fl_value_get_length(Previous))
        {
            return false;
        }
        for (std::size_t I = 0; I < Count; ++I)
        {
            if (!fl_value_equal(fl_value_get_map_key(Previous, I), fl_value_get_map_key(Next, I)))
            {
                return fl_value_equal(Previous, Next);
            }
            auto* Before = fl_value_get_map_value(Previous, I);
            auto* After = fl_value_get_map_value(Next, I);
            // 重复发布时设备列表由两份消息共同持有，不需要递归遍历每台设备。
            if (Before != After && !fl_value_equal(Before, After))
            {
                return false;
            }
        }
        return true;
    }

    std::string TextArg(FlValue* Args, const char* Key)
    {
        auto* V = Field(Args, Key);
        if (!V || fl_value_get_type(V) != FL_VALUE_TYPE_STRING)
            throw std::runtime_error("请求中的文本字段无效。");
        return fl_value_get_string(V);
    }

    bool BoolArg(FlValue* Args, const char* Key)
    {
        auto* V = Field(Args, Key);
        if (!V || fl_value_get_type(V) != FL_VALUE_TYPE_BOOL)
            throw std::runtime_error("请求中的开关字段无效。");
        return fl_value_get_bool(V);
    }

    lr::VideoConfig ReadQuality(FlValue* Args, lr::VideoConfig Q)
    {
        if (Field(Args, "session") && BoolArg(Args, "session"))
            throw std::runtime_error("请在默认画质中保存设置，然后重新连接。");
        if ((Field(Args, "codec") && TextArg(Args, "codec") != "h264") ||
            (Field(Args, "color") && TextArg(Args, "color") != "sdr") ||
            (Field(Args, "virtualDisplay") && BoolArg(Args, "virtualDisplay")))
            throw std::runtime_error("Linux 主控当前支持 H.264、SDR 和 Windows 实体显示器。");
        auto Update = [Args](const char* Key, unsigned& Slot)
        {
            auto* V = Field(Args, Key);
            if (!V)
                return;
            if (fl_value_get_type(V) != FL_VALUE_TYPE_INT)
                throw std::runtime_error("画质字段需要整数。");
            auto N = fl_value_get_int(V);
            if (N < 0 || N > std::numeric_limits<unsigned>::max())
                throw std::runtime_error("画质数值超出范围。");
            Slot = static_cast<unsigned>(N);
        };
        Update("width", Q.MaxWidth);
        Update("height", Q.MaxHeight);
        Update("fps", Q.Fps);
        Update("bitrateKbps", Q.Kbps);
        Update("maxKbps", Q.NetworkKbps);
        Update("jitterMs", Q.JitterMs);
        if (Field(Args, "software"))
            Q.Software = BoolArg(Args, "software");
        CheckQuality(Q);
        return Q;
    }

    lr::VideoConfig LoadQuality()
    {
        g_autofree char* Path =
            g_build_filename(g_get_user_config_dir(), "lanremote", "viewer-quality.bin", nullptr);
        g_autofree char* Data = nullptr;
        gsize Size = 0;
        g_autoptr(GError) Error = nullptr;
        if (!g_file_get_contents(Path, &Data, &Size, &Error))
        {
            if (g_error_matches(Error, G_FILE_ERROR, G_FILE_ERROR_NOENT))
                return lr::AutomaticVideo;
            throw std::runtime_error("无法读取默认画质，已使用 H.264 默认设置。");
        }
        auto Q = lr::ReadAdvancedConnect({reinterpret_cast<const std::uint8_t*>(Data), Size}).Quality;
        CheckQuality(Q);
        return Q;
    }

    void SaveQuality(const lr::VideoConfig& Q)
    {
        g_autofree char* Dir = g_build_filename(g_get_user_config_dir(), "lanremote", nullptr);
        g_autofree char* Path = g_build_filename(Dir, "viewer-quality.bin", nullptr);
        const auto Data = lr::MakeAdvancedConnect({Q, {}});
        if (g_mkdir_with_parents(Dir, 0700) != 0 ||
            !g_file_set_contents_full(Path, reinterpret_cast<const char*>(Data.data()), Data.size(),
                static_cast<GFileSetContentsFlags>(
                    G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE),
                0600, nullptr))
            throw std::runtime_error("无法写入当前用户目录中的默认画质。");
    }

} // namespace lanremote
