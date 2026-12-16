#include <LanRemote/Media/Detail/EndpointState.hpp>
#include <LanRemote/Media/Detail/GstHelpers.hpp>

#include <algorithm>
#include <charconv>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace lr::media
{
    namespace
    {
        template<class T>
        auto ParseNumber(std::string_view Text, T& Result) noexcept
            -> bool
        {
            const auto Parsed = std::from_chars(Text.data(), Text.data() + Text.size(), Result);
            return Parsed.ec == std::errc() && Parsed.ptr == Text.data() + Text.size();
        }

        auto EqualsIgnoreAsciiCase(std::string_view Left, std::string_view Right) noexcept
            -> bool
        {
            if (Left.size() != Right.size())
            {
                return false;
            }
            for (std::size_t Pos = 0; Pos < Left.size(); ++Pos)
            {
                const auto A = static_cast<unsigned char>(Left[Pos]);
                const auto B = static_cast<unsigned char>(Right[Pos]);
                const auto LowA = (A >= 'A' && A <= 'Z') ? static_cast<unsigned char>(A + 32) : A;
                const auto LowB = (B >= 'A' && B <= 'Z') ? static_cast<unsigned char>(B + 32) : B;
                if (LowA != LowB)
                {
                    return false;
                }
            }
            return true;
        }

        auto AllowedIceAddress(IPv4 Ip, IPv4 Peer, const IceConfig& Ice) noexcept
            -> bool
        {
            if (Ice.Route == MediaRoute::Lan)
            {
                return Ip == Peer;
            }
            if (Ice.Route == MediaRoute::TurnUdp || Ice.Route == MediaRoute::TurnTls)
            {
                return Ip == Ice.Relay;
            }
            return Ip.IsPublicUnicast() || (Ice.LoopbackTest && Ip.Value == 0x7f000001);
        }

        auto CheckConnection(const GstSDPConnection* Connection, IPv4 Peer, const IceConfig& Ice)
            -> void
        {
            if (!Connection || !Connection->nettype)
            {
                return;
            }
            if (!Connection->addrtype || !Connection->address ||
                std::string_view(Connection->nettype) != "IN" ||
                std::string_view(Connection->addrtype) != "IP4" ||
                (std::string_view(Connection->address) != "0.0.0.0" &&
                    !AllowedIceAddress(IPv4::Parse(Connection->address).value_or(IPv4{}), Peer, Ice)))
            {
                throw ProtocolError("SDP address outside the authenticated IPv4 link");
            }
        }

        auto KeepPeerCandidates(GstSDPMessage* Message, IPv4 Peer, const IceConfig& Ice)
            -> unsigned
        {
            unsigned Kept = 0;
            for (guint MediaIndex = 0; MediaIndex < gst_sdp_message_medias_len(Message); ++MediaIndex)
            {
                auto* Media = const_cast<GstSDPMedia*>(gst_sdp_message_get_media(Message, MediaIndex));
                for (gint Index = static_cast<gint>(gst_sdp_media_attributes_len(Media)) - 1; Index >= 0;
                    --Index)
                {
                    const auto* Attribute = gst_sdp_media_get_attribute(Media, static_cast<guint>(Index));
                    if (Attribute && std::string_view(Attribute->key) == "candidate")
                    {
                        if (Attribute->value && ValidIceCandidate(Attribute->value, Peer, Ice))
                        {
                            ++Kept;
                        }
                        else
                        {
                            gst_sdp_media_remove_attribute(Media, static_cast<guint>(Index));
                        }
                    }
                }
            }
            return Kept;
        }

        auto ValidatedSdp(std::string_view Text, IPv4 Peer, bool Sending, VideoCodec Codec, bool Audio,
            const IceConfig& Ice, LanPorts Ports = LanPorts::Application, bool DirectVideo = false)
            -> detail::SdpPtr
        {
            if (Text.empty() || Text.size() > MaxMessage ||
                std::ranges::any_of(Text,
                    [](unsigned char C) { return C != '\r' && C != '\n' && (C < 32 || C > 126); }))
            {
                throw ProtocolError("invalid SDP encoding");
            }
            GstSDPMessage* Raw = nullptr;
            gst_sdp_message_new(&Raw);
            auto Message = detail::SdpPtr(Raw);
            const guint Tracks = (DirectVideo ? 1u : 2u) + (Audio ? 1u : 0u);
            if (!Raw ||
                gst_sdp_message_parse_buffer(reinterpret_cast<const guint8*>(Text.data()),
                    static_cast<guint>(Text.size()), Raw) != GST_SDP_OK ||
                gst_sdp_message_medias_len(Raw) != Tracks)
            {
                throw ProtocolError("unexpected WebRTC track count");
            }
            CheckConnection(gst_sdp_message_get_connection(Raw), Peer, Ice);
            unsigned Candidates = 0;
            std::string LastRejectedCandidate;
            if (gst_sdp_message_get_attribute_val(Raw, "candidate"))
            {
                throw ProtocolError("session-level ICE candidate rejected");
            }
            const auto* Group = gst_sdp_message_get_attribute_val(Raw, "group");
            if (Tracks > 1 && (!Group || !std::string_view(Group).starts_with("BUNDLE ")))
            {
                throw ProtocolError("BUNDLE is required");
            }
            for (guint I = 0; I < Tracks; ++I)
            {
                const auto* Media = gst_sdp_message_get_media(Raw, I);
                if (!Media || !gst_sdp_media_get_media(Media) || !gst_sdp_media_get_proto(Media))
                {
                    throw ProtocolError("invalid SDP track");
                }
                const std::string_view MediaType = gst_sdp_media_get_media(Media);
                const std::string_view Protocol = gst_sdp_media_get_proto(Media);
                const bool IsVideoTrack = !DirectVideo && I == 0;
                const bool IsAudioTrack = Audio && (DirectVideo ? I == 0 : I == 1);
                if (IsVideoTrack || IsAudioTrack)
                {
                    const bool AudioTrack = IsAudioTrack;
                    const auto ExpectedPayload = AudioTrack ? std::string_view("111") : std::string_view("96");
                    const auto ExpectedCodec = AudioTrack ? std::string_view("111 opus/48000/2")
                        : Codec == VideoCodec::Av1        ? std::string_view("96 av1/90000")
                        : Codec == VideoCodec::Hevc       ? std::string_view("96 h265/90000")
                                                          : std::string_view("96 h264/90000");
                    bool FoundFormat = false;
                    for (guint F = 0; F < gst_sdp_media_formats_len(Media); ++F)
                    {
                        if (std::string_view(gst_sdp_media_get_format(Media, F)) == ExpectedPayload)
                        {
                            FoundFormat = true;
                            break;
                        }
                    }
                    bool FoundRtpMap = false;
                    for (guint A = 0; A < gst_sdp_media_attributes_len(Media); ++A)
                    {
                        const auto* Attr = gst_sdp_media_get_attribute(Media, A);
                        if (Attr && Attr->key && Attr->value && std::string_view(Attr->key) == "rtpmap" &&
                            EqualsIgnoreAsciiCase(Attr->value, ExpectedCodec))
                        {
                            FoundRtpMap = true;
                            break;
                        }
                    }
                    const bool ExactSingleFormat =
                        Ports != LanPorts::SystemAssigned ? gst_sdp_media_formats_len(Media) == 1 : FoundFormat;
                    if (MediaType != (AudioTrack ? "audio" : "video") || Protocol != "UDP/TLS/RTP/SAVPF" ||
                        !FoundRtpMap || !ExactSingleFormat ||
                        std::string_view(gst_sdp_media_get_format(Media, 0)) != ExpectedPayload ||
                        !gst_sdp_media_get_attribute_val(Media, Sending ? "sendonly" : "recvonly") ||
                        !gst_sdp_media_get_attribute_val(Media, "rtcp-mux"))
                    {
                        throw ProtocolError("unexpected RTP codec or direction");
                    }
                }
                else if (MediaType != "application" || Protocol != "UDP/DTLS/SCTP" ||
                    gst_sdp_media_formats_len(Media) != 1 ||
                    std::string_view(gst_sdp_media_get_format(Media, 0)) != "webrtc-datachannel")
                {
                    throw ProtocolError("invalid SDP DataChannel");
                }
                for (guint J = 0; J < gst_sdp_media_connections_len(Media); ++J)
                {
                    CheckConnection(gst_sdp_media_get_connection(Media, J), Peer, Ice);
                }
                std::string FirstRejected;
                auto* MutableMedia = const_cast<GstSDPMedia*>(Media);
                for (gint J = static_cast<gint>(gst_sdp_media_attributes_len(Media)) - 1; J >= 0; --J)
                {
                    const auto* Attribute = gst_sdp_media_get_attribute(Media, static_cast<guint>(J));
                    const std::string_view Key = Attribute->key;
                    if (Key == "candidate")
                    {
                        const bool Valid = Attribute->value &&
                            ValidIceCandidate(Attribute->value, Peer, Ice, Ports) && Candidates < 8;
                        if (Valid)
                        {
                            ++Candidates;
                        }
                        else if (Ports == LanPorts::SystemAssigned)
                        {
                            // Normalize IPv4-mapped IPv6 (::ffff:a.b.c.d) sent by dual-stack mobile sockets.
                            std::string Normalized;
                            if (Attribute->value)
                            {
                                const std::string_view RawVal(Attribute->value);
                                const std::string Mapped = "::ffff:" + Peer.Str();
                                const auto Pos = RawVal.find(Mapped);
                                if (Pos != std::string_view::npos)
                                {
                                    Normalized = std::string(RawVal.substr(0, Pos)) + Peer.Str() +
                                        std::string(RawVal.substr(Pos + Mapped.size()));
                                }
                            }
                            if (!Normalized.empty() && ValidIceCandidate(Normalized, Peer, Ice, Ports) &&
                                Candidates < 8)
                            {
                                gst_sdp_media_remove_attribute(MutableMedia, static_cast<guint>(J));
                                gst_sdp_media_add_attribute(MutableMedia, "candidate", Normalized.c_str());
                                ++Candidates;
                            }
                            else
                            {
                                if (FirstRejected.empty() && Attribute->value)
                                {
                                    FirstRejected = Attribute->value;
                                }
                                gst_sdp_media_remove_attribute(MutableMedia, static_cast<guint>(J));
                            }
                        }
                        else
                        {
                            const std::string Detail =
                                Attribute->value ? std::string(Attribute->value) : std::string("<null>");
                            throw ProtocolError("ICE candidate outside the authenticated IPv4 link (peer=" +
                                Peer.Str() + " cand=" + Detail + ")");
                        }
                    }
                    else if (Key == "remote-candidates" || Key == "rtcp" || Key == "ice-lite")
                    {
                        if (Ports == LanPorts::SystemAssigned)
                        {
                            gst_sdp_media_remove_attribute(MutableMedia, static_cast<guint>(J));
                        }
                        else
                        {
                            throw ProtocolError("unsupported SDP transport attribute");
                        }
                    }
                }
                if (!Candidates && !FirstRejected.empty())
                {
                    LastRejectedCandidate = std::move(FirstRejected);
                }
            }
            if (!Candidates)
            {
                if (!LastRejectedCandidate.empty())
                {
                    std::istringstream Bad{LastRejectedCandidate};
                    std::string F0, F1, F2, F3, F4, F5, F6, F7, F8;
                    Bad >> F0 >> F1 >> F2 >> F3 >> F4 >> F5 >> F6 >> F7 >> F8;
                    throw ProtocolError("ICE_reject p=" + Peer.Str() + " a=" + F4 + " pt=" + F5 +
                        " k=" + F7 + " x=" + F8 + " pr=" + F2);
                }
                throw ProtocolError("SDP has no approved ICE candidate");
            }
            return Message;
        }

        auto QueryNetworkStats(GstElement* Rtc,
            const std::shared_ptr<detail::NetworkMeasurements>& Values)
            -> void
        {
            auto* Data = new std::shared_ptr<detail::NetworkMeasurements>(Values);
            auto* Promise = gst_promise_new_with_change_func(
                [](GstPromise* Completed, gpointer UserData)
                {
                    if (gst_promise_wait(Completed) != GST_PROMISE_RESULT_REPLIED)
                    {
                        return;
                    }
                    const auto* Report = gst_promise_get_reply(Completed);
                    if (!Report)
                    {
                        return;
                    }
                    auto& Result = **static_cast<std::shared_ptr<detail::NetworkMeasurements>*>(UserData);
                    std::string_view Selected;
                    for (gint I = 0; I < gst_structure_n_fields(Report); ++I)
                    {
                        const auto* Value =
                            gst_structure_get_value(Report, gst_structure_nth_field_name(Report, I));
                        if (!GST_VALUE_HOLDS_STRUCTURE(Value))
                        {
                            continue;
                        }
                        const auto* StatsStruct = gst_value_get_structure(Value);
                        if (const auto* Id = gst_structure_get_string(StatsStruct, "selected-candidate-pair-id"))
                        {
                            Selected = Id;
                        }
                        if (gst_structure_has_name(StatsStruct, "candidate-pair") && Result.Rtt.load() < 0.0)
                        {
                            double Seconds = 0.0;
                            if (gst_structure_get_double(StatsStruct, "current-round-trip-time", &Seconds) &&
                                Seconds > 0.0)
                            {
                                Result.Rtt = Seconds * 1000.0;
                            }
                        }
                        const auto* Kind = gst_structure_get_string(StatsStruct, "kind");
                        if (!gst_structure_has_name(StatsStruct, "inbound-rtp") || !Kind ||
                            std::string_view(Kind) != "video")
                        {
                            continue;
                        }
                        double Jitter = 0.0;
                        gint64 Lost = 0;
                        guint64 Received = 0;
                        if (gst_structure_get_double(StatsStruct, "jitter", &Jitter))
                        {
                            Result.Jitter = Jitter * 1000.0;
                        }
                        if (gst_structure_get_int64(StatsStruct, "packets-lost", &Lost))
                        {
                            Result.Lost = std::max<gint64>(0, Lost);
                        }
                        if (gst_structure_get_uint64(StatsStruct, "packets-received", &Received))
                        {
                            Result.Received = Received;
                        }
                    }
                    if (Selected.empty())
                    {
                        return;
                    }
                    const auto* SelectedValue = gst_structure_get_value(Report, Selected.data());
                    if (SelectedValue && GST_VALUE_HOLDS_STRUCTURE(SelectedValue))
                    {
                        double Seconds = 0.0;
                        if (gst_structure_get_double(gst_value_get_structure(SelectedValue),
                                "current-round-trip-time", &Seconds))
                        {
                            Result.Rtt = Seconds * 1000.0;
                        }
                    }
                },
                Data,
                [](gpointer Owned)
                {
                    delete static_cast<std::shared_ptr<detail::NetworkMeasurements>*>(Owned);
                });
            g_signal_emit_by_name(Rtc, "get-stats", nullptr, Promise);
            gst_promise_unref(Promise);
        }
    } // namespace

    bool ValidIceCandidate(std::string_view Text, IPv4 Peer, const IceConfig& Ice, LanPorts Ports)
    {
        if (Text.starts_with("candidate:"))
        {
            Text.remove_prefix(10);
        }
        if (Text.size() > 240 || std::ranges::any_of(Text, [](char C) { return C < 32 || C > 126; }))
        {
            return false;
        }
        std::istringstream Tokens{std::string(Text)};
        std::string Foundation, Component, Protocol, Priority, AddressText, Port, Typ, Kind, Extra;
        if (!(Tokens >> Foundation >> Component >> Protocol >> Priority >> AddressText >> Port >> Typ >> Kind))
        {
            return false;
        }
        unsigned Prio = 0;
        unsigned Number = 0;
        const auto Ip = IPv4::Parse(AddressText);
        if (Foundation.size() > 32 || Component != "1" || (Protocol != "UDP" && Protocol != "udp") ||
            !ParseNumber(Priority, Prio) || !Prio || !Ip || !AllowedIceAddress(*Ip, Peer, Ice) ||
            !ParseNumber(Port, Number) || Number < 1024 || Number > 65535 || Typ != "typ")
        {
            return false;
        }
        if (Ice.Route == MediaRoute::Lan &&
            (Kind != "host" ||
                (Ports == LanPorts::Application && (Number < FirstMediaPort || Number > LastMediaPort))))
        {
            return false;
        }
        if (Ice.Route == MediaRoute::Internet && Kind != "host" && Kind != "srflx")
        {
            return false;
        }
        if ((Ice.Route == MediaRoute::TurnUdp || Ice.Route == MediaRoute::TurnTls) && Kind != "relay")
        {
            return false;
        }
        while (Tokens >> Extra)
        {
            std::string Value;
            unsigned Parsed = 0;
            if (!(Tokens >> Value))
            {
                return false;
            }
            if (Ice.Route != MediaRoute::Lan && Kind != "host" && Extra == "raddr")
            {
                if (!IPv4::Parse(Value))
                {
                    return false;
                }
            }
            else if (Ice.Route != MediaRoute::Lan && Kind != "host" && Extra == "rport")
            {
                if (!ParseNumber(Value, Parsed) || Parsed > 65535)
                {
                    return false;
                }
            }
            else if (Extra == "ufrag")
            {
                if (Value.empty() || Value.size() > 64)
                {
                    return false;
                }
            }
            else if ((Extra != "generation" && Extra != "network-id" && Extra != "network-cost") ||
                !ParseNumber(Value, Parsed))
            {
                return false;
            }
        }
        return true;
    }

    bool ValidHostCandidate(std::string_view Text, IPv4 Peer)
    {
        return ValidIceCandidate(Text, Peer, {});
    }

    auto Endpoint::EndpointState::ConfigureIce()
        -> void
    {
        GstWebRTCICE* Raw = nullptr;
        g_object_get(Rtc, "ice-agent", &Raw, nullptr);
        const auto Ice = detail::Object(Raw);
        if (!Ice || !detail::HasProperty(Ice.get(), "ice-tcp"))
        {
            throw std::runtime_error("GStreamer libnice ICE agent is unavailable");
        }
        g_object_set(Ice.get(), "ice-tcp", FALSE, "ice-udp", TRUE, "min-rtp-port",
            static_cast<guint>(FirstMediaPort), "max-rtp-port", static_cast<guint>(LastMediaPort),
            nullptr);
        gboolean Accepted = FALSE;
        g_signal_emit_by_name(Ice.get(), "add-local-ip-address", Options.Local.Str().c_str(), &Accepted);
        if (!Accepted)
        {
            throw std::runtime_error("ICE could not bind the authenticated local interface");
        }
        if (!Options.Ice.StunUri.empty())
        {
            g_object_set(Rtc, "stun-server", Options.Ice.StunUri.c_str(), nullptr);
        }
        if (!Options.Ice.TurnUri.empty())
        {
            g_object_set(Rtc, "ice-transport-policy", GST_WEBRTC_ICE_TRANSPORT_POLICY_RELAY,
                "turn-server", Options.Ice.TurnUri.c_str(), nullptr);
        }
    }

    auto Endpoint::EndpointState::AttachReceiverPadLink()
        -> void
    {
        g_signal_connect(Rtc, "pad-added",
            G_CALLBACK(+[](GstElement*, GstPad* Pad, gpointer Data)
                {
                    auto& Self = *static_cast<EndpointState*>(Data);
                    if (GST_PAD_DIRECTION(Pad) != GST_PAD_SRC)
                    {
                        return;
                    }
                    GstWebRTCRTPTransceiver* Raw = nullptr;
                    g_object_get(Pad, "transceiver", &Raw, nullptr);
                    const auto Transceiver = detail::Gobject(Raw);
                    auto Kind = GST_WEBRTC_KIND_UNKNOWN;
                    if (Transceiver)
                    {
                        g_object_get(Transceiver.get(), "kind", &Kind, nullptr);
                    }
                    auto* Branch = Kind == GST_WEBRTC_KIND_VIDEO ? Self.Video
                        : Kind == GST_WEBRTC_KIND_AUDIO          ? Self.Audio
                                                                 : nullptr;
                    const auto InputPad = detail::StaticPad(Branch, "sink");
                    if (!InputPad || gst_pad_link(Pad, InputPad.get()) != GST_PAD_LINK_OK)
                    {
                        Self.LinkError = true;
                    }
                }),
            this);
    }

#ifndef _WIN32
    auto Endpoint::EndpointState::SetLinuxReceiveCaps(const GstSDPMedia* Offer)
        -> void
    {
        auto Caps = detail::CapsFromString(
            "application/x-rtp,media=video,encoding-name=H264,payload=96,clock-rate=90000");
        // webrtcbin requires local codec preferences to include the offered transport feedback extension.
        const auto Mapping = std::string("3 ") + detail::TwccUri;
        for (guint I = 0; I < gst_sdp_media_attributes_len(Offer); ++I)
        {
            const auto* Attribute = gst_sdp_media_get_attribute(Offer, I);
            if (g_str_equal(Attribute->key, "extmap") && Attribute->value && Mapping == Attribute->value)
            {
                gst_caps_set_simple(Caps.get(), "extmap-3", G_TYPE_STRING, detail::TwccUri, nullptr);
                break;
            }
        }
        if (ReceiveTransceiver)
        {
            g_object_set(ReceiveTransceiver.get(), "codec-preferences", Caps.get(), nullptr);
        }
        else
        {
            GstWebRTCRTPTransceiver* Raw = nullptr;
            g_signal_emit_by_name(Rtc, "add-transceiver", GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_RECVONLY,
                Caps.get(), &Raw);
            if (!Raw)
            {
                throw std::runtime_error("cannot create H.264 receive transceiver");
            }
            ReceiveTransceiver.reset(Raw);
        }
    }
#endif

    auto Endpoint::EndpointState::SampleNetwork()
        -> void
    {
        const auto Now = Clock::now();
        if (Now < NextStats)
        {
            return;
        }
        NextStats = Now + std::chrono::seconds(1);
#ifdef _WIN32
        if (DirectTransport)
        {
            return;
        }
#endif
        QueryNetworkStats(Rtc, NetworkStats);
        const auto RawLost = NetworkStats->Lost.load(std::memory_order_relaxed);
        const auto CurLost = RawLost > 0 ? static_cast<std::uint64_t>(RawLost) : 0ull;
        const auto DeltaLost = CurLost >= LastSampledLost ? CurLost - LastSampledLost : 0ull;
        LastSampledLost = CurLost;
        if (!Options.Sending || !Options.Video.NetworkKbps)
        {
            return;
        }
        const auto Limit = Options.Video.JitterMs <= 25
            ? std::min(Options.Video.Kbps, Options.EncoderLimitKbps)
            : Options.EncoderLimitKbps;
        // 局域网当前统计窗口零丢包时，VBR 空闲桌面码率低于上限不代表拥塞，保持用户目标码率上限。
        if (Options.Ice.Route == MediaRoute::Lan && DeltaLost == 0)
        {
            SetBitrate(Limit);
            return;
        }
        SetBitrate(AdaptiveTargetKbps(TargetKbps.load(std::memory_order_relaxed), AvailableBps, Limit));
    }

    auto Endpoint::EndpointState::PollSignaling()
        -> void
    {
        auto Pending = Reply;
        if (!Pending)
        {
            return;
        }
        std::scoped_lock Lock(Pending->Mutex);
        if (!Pending->Done)
        {
            return;
        }
        if (!Pending->Error.empty())
        {
            throw std::runtime_error(Pending->Error);
        }
        const auto Completed = Job;
        Job = SignalingJob::None;
        Reply.reset();
        if (Completed == SignalingJob::RemoteOffer)
        {
            Reply = detail::EmitWebRtcAction(Rtc, "create-answer", "answer", nullptr);
            Job = SignalingJob::CreateAnswer;
        }
        else if (Completed == SignalingJob::CreateOffer || Completed == SignalingJob::CreateAnswer)
        {
            Reply = detail::EmitWebRtcAction(Rtc, "set-local-description", nullptr, Pending->Description);
            Job = SignalingJob::LocalSet;
        }
        else if (Completed == SignalingJob::LocalSet)
        {
            LocalSet = true;
        }
    }

    void Endpoint::Offer()
    {
        auto& S = *State;
        S.Reply = detail::EmitWebRtcAction(S.Rtc, "create-offer", "offer", nullptr);
        S.Job = EndpointState::SignalingJob::CreateOffer;
    }

    void Endpoint::SetRemote(std::string_view Sdp)
    {
        auto& S = *State;
        const bool IsOffer = !S.Options.Sending;
        auto Parsed = ValidatedSdp(Sdp, S.Options.Peer, !S.Options.Sending, S.Options.Video.Codec,
            S.Options.Audio, S.Options.Ice, S.Options.PeerPorts, S.Options.DirectLanKey.has_value());
#ifndef _WIN32
        if (IsOffer)
        {
            S.SetLinuxReceiveCaps(gst_sdp_message_get_media(Parsed.get(), 0));
        }
#endif
        const auto Desc = detail::WebRtcDescPtr(gst_webrtc_session_description_new(
            IsOffer ? GST_WEBRTC_SDP_TYPE_OFFER : GST_WEBRTC_SDP_TYPE_ANSWER, Parsed.release()));
        S.Reply = detail::EmitWebRtcAction(S.Rtc, "set-remote-description", nullptr, Desc.get());
        S.Job = IsOffer ? EndpointState::SignalingJob::RemoteOffer
                        : EndpointState::SignalingJob::RemoteAnswer;
    }

    std::optional<std::uint16_t> Endpoint::LocalUdpPort() const
    {
        const auto& S = *State;
        if (!S.LocalSet || S.Options.Ice.Route != MediaRoute::Internet)
        {
            return {};
        }
        GstWebRTCSessionDescription* Raw = nullptr;
        g_object_get(S.Rtc, "local-description", &Raw, nullptr);
        const auto Description = detail::WebRtcDescPtr(Raw);
        if (!Description)
        {
            return {};
        }
        const auto* Media = gst_sdp_message_get_media(Description->sdp, 0);
        if (!Media)
        {
            return {};
        }
        for (guint I = 0; I < gst_sdp_media_attributes_len(Media); ++I)
        {
            const auto* Attribute = gst_sdp_media_get_attribute(Media, I);
            if (std::string_view(Attribute->key) != "candidate" || !Attribute->value ||
                !ValidHostCandidate(Attribute->value, S.Options.Local))
            {
                continue;
            }
            std::istringstream Fields(Attribute->value);
            std::string Part;
            for (unsigned J = 0; J < 5; ++J)
            {
                Fields >> Part;
            }
            unsigned Port{};
            if (Fields >> Port && Port >= FirstMediaPort && Port <= LastMediaPort)
            {
                return static_cast<std::uint16_t>(Port);
            }
        }
        return {};
    }

    std::optional<std::string> Endpoint::LocalDescription(std::optional<Address> Mapped)
    {
        Poll();
        auto& S = *State;
        if (!S.LocalSet)
        {
            return {};
        }
        GstWebRTCICEGatheringState Gathering = GST_WEBRTC_ICE_GATHERING_STATE_NEW;
        g_object_get(S.Rtc, "ice-gathering-state", &Gathering, nullptr);
        const bool Complete = Gathering == GST_WEBRTC_ICE_GATHERING_STATE_COMPLETE;
        // The LAN profile bundles every track onto the authenticated interface's UDP host candidate.
        // Advertise that candidate as soon as it is present. STUN and TURN can yield later candidates.
        if (!Complete && S.Options.Ice.Route != MediaRoute::Lan)
        {
            return {};
        }
        GstWebRTCSessionDescription* Raw = nullptr;
        g_object_get(S.Rtc, "local-description", &Raw, nullptr);
        const auto Description = detail::WebRtcDescPtr(Raw);
        if (!Description)
        {
            return {};
        }
        unsigned Count = KeepPeerCandidates(Description->sdp, S.Options.Local, S.Options.Ice);
        if (Mapped && S.Options.Ice.Route == MediaRoute::Internet && Mapped->Ip.IsPublicUnicast() &&
            Count < 4)
        {
            if (const auto Port = LocalUdpPort())
            {
                const auto Candidate = "987432 1 UDP 1694498815 " + Mapped->Ip.Str() + ' ' +
                    std::to_string(Mapped->Port) + " typ srflx raddr " + S.Options.Local.Str() + " rport " +
                    std::to_string(*Port);
                auto* First = const_cast<GstSDPMedia*>(gst_sdp_message_get_media(Description->sdp, 0));
                if (First && gst_sdp_media_add_attribute(First, "candidate", Candidate.c_str()) == GST_SDP_OK)
                {
                    ++Count;
                }
            }
        }
        if (!Count)
        {
            if (!Complete)
            {
                return {};
            }
            throw std::runtime_error("the WebRTC path has no approved local ICE candidate");
        }
        auto Result = detail::OwnedString(gst_sdp_message_as_text(Description->sdp));
        (void)ValidatedSdp(Result, S.Options.Local, S.Options.Sending, S.Options.Video.Codec, S.Options.Audio,
            S.Options.Ice, S.Options.PeerPorts, S.Options.DirectLanKey.has_value());
        return Result;
    }

    bool Endpoint::Connected() const
    {
        GstWebRTCPeerConnectionState Status = GST_WEBRTC_PEER_CONNECTION_STATE_NEW;
        g_object_get(State->Rtc, "connection-state", &Status, nullptr);
        return Status == GST_WEBRTC_PEER_CONNECTION_STATE_CONNECTED;
    }
} // namespace lr::media
