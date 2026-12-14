#include "Runtime/State.hpp"

#include <LanRemote/Core/AsyncRuntime.hpp>

#include <windows.h>
#include <shlobj.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace lr::windows::runtime
{
    Denied::Denied(Rejection Value)
        : std::runtime_error(Message(Value)), Reason(Value)
    {
    }

    auto Denied::Message(Rejection Value)
        -> const char*
    {
        switch (Value)
        {
        case Rejection::Declined:
            return "connection declined or confirmation timed out";
        case Rejection::Expired:
            return "pairing code expired or already used";
        case Rejection::Busy:
            return "the other device is busy";
        case Rejection::Unavailable:
            return "the other desktop or its media backend is unavailable";
        case Rejection::Untrusted:
            return "the other device revoked trust";
        case Rejection::Display:
            return "the host needs a native 7680x4320 display for AV1";
        case Rejection::Monitor:
            return "the selected capture display is no longer available";
        case Rejection::Codec:
            return "the host AV1 hardware encoder is unavailable";
        case Rejection::VirtualDisplay:
            return "the host virtual display is disabled or unavailable";
        case Rejection::Hdr:
            return "the host display does not have active HDR";
        case Rejection::Internet:
            return "the Internet transport is disabled or unavailable";
        case Rejection::RelayCertificate:
            return "the TURN TLS certificate is invalid or changed";
        default:
            return "the other device rejected the request";
        }
    }

    auto RandomDigest()
        -> Digest
    {
        Digest Result{};
        if (RAND_bytes(Result.data(), static_cast<int>(Result.size())) != 1)
        {
            throw std::runtime_error("random generator failed");
        }
        return Result;
    }

    auto LockStore(const std::filesystem::path& Directory)
        -> std::shared_ptr<void>
    {
        std::filesystem::create_directories(Directory);
        auto Handle = CreateFileW((Directory / "running.lock").c_str(), GENERIC_READ | GENERIC_WRITE,
            0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (Handle == INVALID_HANDLE_VALUE)
        {
            throw std::runtime_error("device profile is already open or inaccessible");
        }
        return std::shared_ptr<void>(Handle, [](void* FileHandle) { CloseHandle(FileHandle); });
    }

    auto Pause(std::chrono::milliseconds Duration)
        -> asio::awaitable<void>
    {
        asio::steady_timer Timer(co_await asio::this_coro::executor);
        Timer.expires_after(Duration);
        co_await Timer.async_wait(asio::use_awaitable);
    }

    auto CloseEndpoint(std::unique_ptr<media::Endpoint>& Endpoint, bool WaitForRelay)
        -> asio::awaitable<void>
    {
        if (Endpoint && WaitForRelay)
        {
            Endpoint->BeginClose();
            const auto Until = Clock::now() + std::chrono::milliseconds(600);
            while (!Endpoint->CloseComplete() && Clock::now() < Until)
            {
                co_await Pause(std::chrono::milliseconds(20));
            }
        }
        Endpoint.reset();
    }

    auto CloseMedia(std::unique_ptr<media::Endpoint>& Endpoint,
        std::unique_ptr<TurnTlsBridge>& Bridge)
        -> asio::awaitable<void>
    {
        // Keep the TURN bridge alive to forward the ICE allocation release.
        co_await CloseEndpoint(Endpoint, static_cast<bool>(Bridge));
        Bridge.reset();
    }

    auto IpOf(const Tcp::endpoint& Endpoint)
        -> IPv4
    {
        return Endpoint.address().is_v4() ? IPv4{Endpoint.address().to_v4().to_uint()} : IPv4{};
    }

    auto StatusCategory(std::string_view Status)
        -> const char*
    {
        if (Status.empty())
        {
            return "ok";
        }
        if (Status == "paired")
        {
            return "paired";
        }
        if (Status.starts_with("waiting for local confirmation"))
        {
            return "pairing-confirmation";
        }
        if (Status == "pairing cancelled")
        {
            return "pairing-cancelled";
        }
        if (Status == "pairing code already used")
        {
            return "pairing-replayed";
        }
        if (Status.find("pairing code expired") != std::string_view::npos ||
            Status == "pairing code passed its advertised deadline")
        {
            return "pairing-expired";
        }
        if (Status == "self-hosted device is offline")
        {
            return "peer-offline";
        }
        if (Status == "the other desktop or its media backend is unavailable")
        {
            return "peer-unavailable";
        }
        if (Status == MediaInterrupted)
        {
            return "media-interrupted";
        }
        if (Status == InputBackedUp)
        {
            return "input-recovering";
        }
        if (Status == MediaRecoveryTimeout)
        {
            return "media-recovery-timeout";
        }
        if (Status == InputRecoveryTimeout)
        {
            return "input-recovery-timeout";
        }
        if (Status == RelayRenewal)
        {
            return "relay-renewal";
        }
        if (Status == RemoteClosed)
        {
            return "remote-closed";
        }
        if (Status == FormatRestoreFailure)
        {
            return "media-format-restore";
        }
        if (Status.starts_with(PresentationFault))
        {
            return "media-presentation";
        }
        if (Status == "the signaling connection was interrupted")
        {
            return "signaling-interrupted";
        }
        if (Status == "media packets stopped while the sender was active")
        {
            return "media-packets-stalled";
        }
        if (Status.find("certificate") != std::string_view::npos ||
            Status.find("trust") != std::string_view::npos)
        {
            return "trust";
        }
        if (Status.find("pairing") != std::string_view::npos ||
            Status.find("declined") != std::string_view::npos)
        {
            return "authorization";
        }
        if (Status.find("desktop") != std::string_view::npos ||
            Status.find("display") != std::string_view::npos)
        {
            return "desktop";
        }
        if (Status.find("WebRTC") != std::string_view::npos ||
            Status.find("media") != std::string_view::npos ||
            Status.find("encoder") != std::string_view::npos ||
            Status.find("video") != std::string_view::npos)
        {
            return "media";
        }
        if (Status.find("connection") != std::string_view::npos ||
            Status.find("interface") != std::string_view::npos ||
            Status.find("timed out") != std::string_view::npos)
        {
            return "network";
        }
        return "operation";
    }

    auto Totals(const media::Stats& Stats, std::size_t Count)
        -> Bytes
    {
        Bytes Output;
        const std::array Values{Stats.Frames, Stats.RtpBytes, std::uint64_t{Stats.TargetKbps},
            std::uint64_t{Stats.AvailableKbps}, Stats.CaptureFrames,
            (std::uint64_t{Stats.CaptureWidth} << 32) | Stats.CaptureHeight};
        for (const auto Value : std::span(Values).first(Count))
        {
            for (int Shift = 56; Shift >= 0; Shift -= 8)
            {
                Output.push_back(static_cast<std::uint8_t>(Value >> Shift));
            }
        }
        return Output;
    }

    auto ReadTotals(std::span<const std::uint8_t> Input, std::size_t Count)
        -> std::array<std::uint64_t, 6>
    {
        if (Input.size() != Count * 8)
        {
            throw ProtocolError("invalid heartbeat statistics");
        }
        std::array<std::uint64_t, 6> Values{};
        for (auto& Value : std::span(Values).first(Count))
        {
            for (const auto Octet : Input.first(8))
            {
                Value = (Value << 8) | Octet;
            }
            Input = Input.subspan(8);
        }
        return Values;
    }

    auto CheckReject(const Message& Msg)
        -> void
    {
        if (Msg.Kind == Kind::Reject)
        {
            if (Msg.Body.size() != 1)
            {
                throw ProtocolError("invalid rejection");
            }
            throw Denied(static_cast<Rejection>(Msg.Body[0]));
        }
    }

    auto Sha256Concat(std::initializer_list<std::span<const std::uint8_t>> Parts)
        -> Digest
    {
        const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> Ctx(
            EVP_MD_CTX_new(), EVP_MD_CTX_free);
        if (!Ctx || EVP_DigestInit_ex(Ctx.get(), EVP_sha256(), nullptr) != 1)
        {
            return {};
        }
        for (const auto Part : Parts)
        {
            if (!Part.empty() && EVP_DigestUpdate(Ctx.get(), Part.data(), Part.size()) != 1)
            {
                return {};
            }
        }
        Digest Result{};
        unsigned int Length = 0;
        (void)EVP_DigestFinal_ex(Ctx.get(), Result.data(), &Length);
        return Result;
    }

    auto BytesView(std::string_view Text) noexcept
        -> std::span<const std::uint8_t>
    {
        return {reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()};
    }

    auto DeriveAccountLanSecret(std::string_view User, std::string_view Password)
        -> Digest
    {
        constexpr std::string_view Prefix = "LanRemote-AccountSecret-v1|";
        constexpr std::uint8_t Sep = '|';
        return Sha256Concat({BytesView(Prefix), BytesView(User),
            std::span<const std::uint8_t>(&Sep, 1), BytesView(Password)});
    }

    auto DeriveAccountLanTag(const Digest& Secret)
        -> std::array<std::uint8_t, 16>
    {
        constexpr std::string_view Prefix = "LanRemote-BeaconTag-v1|";
        const auto Full = Sha256Concat({BytesView(Prefix), Secret});
        std::array<std::uint8_t, 16> Tag{};
        std::ranges::copy_n(Full.begin(), Tag.size(), Tag.begin());
        return Tag;
    }

    auto ComputeAccountLanProof(const Digest& Secret, const Digest& ClientFp,
        const Digest& ServerFp)
        -> Digest
    {
        constexpr std::string_view Prefix = "LanRemote-LanAccountAuth-v1";
        Bytes Input;
        Input.reserve(Prefix.size() + ClientFp.size() + ServerFp.size());
        Input.insert(Input.end(), Prefix.begin(), Prefix.end());
        Input.insert(Input.end(), ClientFp.begin(), ClientFp.end());
        Input.insert(Input.end(), ServerFp.begin(), ServerFp.end());
        Digest Result{};
        unsigned int Length = 0;
        if (!HMAC(EVP_sha256(), Secret.data(), static_cast<int>(Secret.size()), Input.data(),
                Input.size(), Result.data(), &Length) ||
            Length != Result.size())
        {
            throw std::runtime_error("account LAN authentication failed");
        }
        return Result;
    }

    auto VerifyAccountLanProof(const Digest& Secret, const Digest& ClientFp,
        const Digest& ServerFp, std::span<const std::uint8_t> Received)
        -> bool
    {
        if (Received.size() != Digest{}.size())
        {
            return false;
        }
        const auto Expected = ComputeAccountLanProof(Secret, ClientFp, ServerFp);
        return CRYPTO_memcmp(Expected.data(), Received.data(), Expected.size()) == 0;
    }

    auto DefaultClipboardStagingRoot(const std::filesystem::path& ProfileDir, bool ManagedReceiver)
        -> std::filesystem::path
    {
        if (ManagedReceiver)
        {
            PWSTR Raw = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &Raw)) && Raw)
            {
                const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> Guard(Raw, CoTaskMemFree);
                return std::filesystem::path(Guard.get()) / L"LanRemote" / L"ClipboardCache";
            }
        }
        return ProfileDir / L"ClipboardCache";
    }
} // namespace lr::windows::runtime

namespace lr::windows
{
    auto DesktopService::State::LogState(const DesktopState& Latest) noexcept
        -> void
    {
        try
        {
            const auto Now = Clock::now();
            const auto& Session = Latest.Session;
            const bool Streaming = Session.Phase == Phase::Streaming;
            const std::array InputState{Session.InputBlocked, Session.InputCovered,
                Session.InputPaused, Session.InputIntegrityBlocked};
            if (Logged && Latest.Accepting == LoggedAccepting && Session.Phase == LoggedPhase &&
                Latest.Status == LoggedStatus && InputState == LoggedInputState &&
                (!Streaming || Now < NextStats))
            {
                return;
            }
            Logged = true;
            LoggedAccepting = Latest.Accepting;
            LoggedPhase = Session.Phase;
            LoggedStatus = Latest.Status;
            LoggedInputState = InputState;
            NextStats = Now + std::chrono::seconds(5);
            SYSTEMTIME Utc{};
            GetSystemTime(&Utc);
            std::ostringstream Log;
            const auto* Category = runtime::StatusCategory(Latest.Status);
            Log << std::setfill('0') << std::setw(4) << Utc.wYear << '-' << std::setw(2)
                << Utc.wMonth << '-' << std::setw(2) << Utc.wDay << 'T' << std::setw(2)
                << Utc.wHour << ':' << std::setw(2) << Utc.wMinute << ':' << std::setw(2)
                << Utc.wSecond << 'Z' << " receiving=" << Latest.Accepting
                << " phase=" << static_cast<unsigned>(Session.Phase) << " host=" << Session.Hosting
                << " generation=" << Session.Generation << " status=" << Category;
            if (!Latest.Status.empty() && std::string_view(Category) == "operation")
            {
                std::string Sanitized;
                Sanitized.reserve(std::min<std::size_t>(Latest.Status.size(), 96));
                for (const unsigned char Ch : Latest.Status)
                {
                    if (Sanitized.size() >= 96)
                    {
                        break;
                    }
                    if (Ch == ' ' || Ch == '\t' || Ch == '\r' || Ch == '\n')
                    {
                        Sanitized.push_back('_');
                    }
                    else if (Ch >= 33 && Ch <= 126)
                    {
                        Sanitized.push_back(static_cast<char>(Ch));
                    }
                }
                if (!Sanitized.empty())
                {
                    Log << " detail=" << Sanitized;
                }
            }
            constexpr std::string_view MediaFault = "TURN media pipeline error ";
            if (Latest.Status.starts_with(MediaFault))
            {
                Log << " media_fault=" << std::string_view(Latest.Status).substr(MediaFault.size());
            }
            else if (Latest.Status.starts_with(runtime::PresentationFault))
            {
                Log << " media_fault="
                    << std::string_view(Latest.Status).substr(runtime::PresentationFault.size());
            }
            if (Streaming)
            {
                Log << std::fixed << std::setprecision(1) << " width=" << Session.Video.Width
                    << " height=" << Session.Video.Height << " send_fps=" << Session.SendFps
                    << " receive_fps=" << Session.ReceiveFps << " rtp_kbps=" << Session.BitrateKbps
                    << " signaling_rtt_ms=" << Session.SignalingRttMs
                    << " render_dropped=" << Session.Video.Dropped
                    << " input_blocked=" << Session.InputBlocked
                    << " input_covered=" << Session.InputCovered
                    << " input_paused=" << Session.InputPaused
                    << " input_moves=" << Session.InputMoves
                    << " input_buttons=" << Session.InputButtons
                    << " fast_pointer=" << Session.Video.FastPointer
                    << " video_frames=" << Session.Video.Frames
                    << " rtp_bytes=" << Session.Video.RtpBytes;
                Log << " input_integrity_blocked=" << Session.InputIntegrityBlocked;
                if (Session.ManagedReceiverInput)
                {
                    Log << " managed_receiver_input=" << *Session.ManagedReceiverInput;
                }
                if (Session.Video.FirstFrame)
                {
                    Log << " stream_ms="
                        << std::chrono::duration_cast<std::chrono::milliseconds>(
                               Now - *Session.Video.FirstFrame)
                               .count();
                }
                if (Session.Capture.Frames)
                {
                    Log << " capture_width=" << Session.Capture.Width
                        << " capture_height=" << Session.Capture.Height
                        << " capture_frames=" << Session.Capture.Frames
                        << " capture_fps=" << Session.Capture.Fps;
                }
                if (Session.Hosting && Session.Video.Backend.starts_with("DXGI / "))
                {
                    Log << " capture_api=dxgi";
                }
                if (Session.Hosting && Session.Video.Backend.starts_with("WGC"))
                {
                    Log << " capture_api=wgc";
                }
                Log << " fps_limit=" << Session.TargetFps;
                if (Session.MediaBufferMs)
                {
                    Log << " playout_buffer_ms=" << Session.MediaBufferMs;
                }
                Log << " target_kbps=" << Session.TargetKbps
                    << " available_kbps=" << Session.AvailableKbps
                    << " encoder_limit_kbps=" << Session.EncoderLimitKbps;
                if (!Session.Hosting)
                {
                    Log << " control_connections=" << Session.ControlConnections;
                }
                if (Session.FirstVideoMs)
                {
                    Log << " first_sink_ms=" << *Session.FirstVideoMs;
                }
                if (Session.VideoChangeMs)
                {
                    Log << " video_change_ms=" << *Session.VideoChangeMs;
                }
                Log << " auth_ms=" << Session.SetupMs.Authenticated
                    << " host_ready_ms=" << Session.SetupMs.HostReady
                    << " receiver_ready_ms=" << Session.SetupMs.ReceiverReady
                    << " answer_sent_ms=" << Session.SetupMs.AnswerSent;
                if (Active)
                {
                    const auto SetupStage = [&](const char* Label, const auto& Time)
                    {
                        if (Time)
                        {
                            Log << ' ' << Label << '='
                                << std::chrono::duration_cast<std::chrono::milliseconds>(
                                       *Time - Active->Clicked)
                                       .count();
                        }
                    };
                    SetupStage("capture_frame_ms", Session.Video.FirstCapture);
                    SetupStage("encoded_keyframe_ms", Session.Video.FirstKeyframe);
                    SetupStage("first_rtp_ms", Session.Video.FirstRtp);
                    SetupStage("decoded_frame_ms", Session.Video.FirstDecode);
                }
                Log << (Session.Hosting ? " encoder_in_frames=" : " decoder_out_frames=")
                    << Session.Video.CodecFrames << " media_rtt_ms=" << Session.Video.MediaRttMs
                    << " media_jitter_ms=" << Session.Video.JitterMs
                    << " packets_received=" << Session.Video.PacketsReceived
                    << " packets_lost=" << Session.Video.PacketsLost;
            }
            constexpr std::string_view Routes[]{"lan", "internet", "turn-udp", "turn-tls"};
            if (Session.Video.CaptureCursor)
            {
                Log << " capture_cursor=" << *Session.Video.CaptureCursor;
            }
            if (Session.Generation)
            {
                Log << " route=" << Routes[static_cast<unsigned>(Session.Route)];
            }
            if (Session.TurnUdpPort)
            {
                Log << " turn_udp_port=" << Session.TurnUdpPort;
            }
            Log << '\n';
            // 将磁盘文件轮转与追加写入下沉至后台计算池，杜绝单线程 Runtime.Io 因杀毒/磁盘 IO 停顿。
            asio::post(AsyncRuntime::Shared().ComputePool(),
                [Path = DiagnosticPath, Line = Log.str(), FileMutex = DiagnosticLogMutex_]() noexcept
                {
                    try
                    {
                        std::scoped_lock Guard(*FileMutex);
                        std::error_code Error;
                        const auto Size = std::filesystem::file_size(Path, Error);
                        if (!Error && Size >= 256 * 1024)
                        {
                            auto Older = Path;
                            Older += L".previous";
                            if (!MoveFileExW(Path.c_str(), Older.c_str(), MOVEFILE_REPLACE_EXISTING))
                            {
                                return;
                            }
                        }
                        std::ofstream Out(Path, std::ios::app);
                        Out << Line;
                    }
                    catch (...)
                    {
                    }
                });
        }
        catch (...)
        {
        }
    }
} // namespace lr::windows
