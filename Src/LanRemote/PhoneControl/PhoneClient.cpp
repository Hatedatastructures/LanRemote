#include <LanRemote/PhoneControl/PhoneControl.hpp>
#include "PhoneWire.hpp"
#include "PhoneMirror.hpp"
#include "PhoneUdp.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <timeapi.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace lr::phone
{
    namespace
    {
        auto Utf8ToWide(std::string_view Text)
            -> std::wstring
        {
            if (Text.empty()) return {};
            const int Needed = MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), nullptr, 0);
            if (Needed <= 0) return {};
            std::wstring Out(static_cast<std::size_t>(Needed), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), Out.data(), Needed);
            return Out;
        }

        auto SendAll(SOCKET Sock, const std::uint8_t* Data, std::size_t Len)
            -> bool
        {
            while (Len > 0)
            {
                const int Sent = send(Sock, reinterpret_cast<const char*>(Data), static_cast<int>(Len), 0);
                if (Sent <= 0) return false;
                Data += Sent;
                Len -= static_cast<std::size_t>(Sent);
            }
            return true;
        }

        auto RecvAll(SOCKET Sock, std::uint8_t* Data, std::size_t Len)
            -> bool
        {
            while (Len > 0)
            {
                const int Got = recv(Sock, reinterpret_cast<char*>(Data), static_cast<int>(Len), 0);
                if (Got <= 0) return false;
                Data += Got;
                Len -= static_cast<std::size_t>(Got);
            }
            return true;
        }

        struct OutgoingCmd
        {
            std::uint8_t Type = 0;
            std::vector<std::uint8_t> Body;
        };
    } // namespace

    struct PhoneController::State : std::enable_shared_from_this<State>
    {
        ~State()
        {
            Stop();
        }

        auto SendEncryptedOn(SOCKET Target, std::uint64_t& Seq, std::uint8_t Type,
            std::span<const std::uint8_t> Payload)
            -> bool
        {
            if (Target == INVALID_SOCKET || !ChannelReady_)
            {
                return false;
            }
            try
            {
                const auto Cipher = detail::EncryptGcmFrame(KeyC2S_, Seq++, Type, Payload);
                const auto Len = static_cast<std::uint32_t>(Cipher.size());
                std::uint8_t LenBe[4]{
                    static_cast<std::uint8_t>((Len >> 24) & 0xFFu),
                    static_cast<std::uint8_t>((Len >> 16) & 0xFFu),
                    static_cast<std::uint8_t>((Len >> 8) & 0xFFu),
                    static_cast<std::uint8_t>(Len & 0xFFu),
                };
                // 将短输入帧的长度和正文合并，避免为每次拖动分别唤醒两次收发线程。
                std::uint8_t Packet[128];
                if (Cipher.size() <= sizeof(Packet) - sizeof(LenBe))
                {
                    std::memcpy(Packet, LenBe, sizeof(LenBe));
                    std::memcpy(Packet + sizeof(LenBe), Cipher.data(), Cipher.size());
                    return SendAll(Target, Packet, sizeof(LenBe) + Cipher.size());
                }
                return SendAll(Target, LenBe, 4) && SendAll(Target, Cipher.data(), Cipher.size());
            }
            catch (...)
            {
                return false;
            }
        }

        auto SendEncrypted(std::uint8_t Type, std::span<const std::uint8_t> Payload)
            -> bool
        {
            std::scoped_lock Lock(WriteMtx_);
            if (DirectSock_ != INVALID_SOCKET)
            {
                return SendEncryptedOn(DirectSock_, DirectWriteSeq_, Type, Payload);
            }
            return SendEncryptedOn(Sock_, WriteSeq_, Type, Payload);
        }

        auto SendControlKeepalive()
            -> bool
        {
            std::scoped_lock Lock(WriteMtx_);
            return SendEncryptedOn(Sock_, WriteSeq_, detail::MsgPing, {});
        }

        // 异步低延迟输入投递：永不阻塞 Win32 UI 线程，自动合并高频 ACTION_MOVE 避免拖动积压
        auto EnqueueControl(std::uint8_t Type, std::vector<std::uint8_t> Body, bool CoalesceMove = false)
            -> void
        {
            {
                std::scoped_lock Lock(InputMtx_);
                if (Stopping_.load(std::memory_order_acquire)) return;
                if (CoalesceMove)
                {
                    PendingMove_ = std::move(Body);
                    HasPendingMove_ = true;
                }
                else
                {
                    if (HasPendingMove_)
                    {
                        InputQueue_.push_back({detail::MsgTouch, std::move(PendingMove_)});
                        HasPendingMove_ = false;
                    }
                    if (InputQueue_.size() >= 64)
                    {
                        InputQueue_.pop_front();
                    }
                    InputQueue_.push_back({Type, std::move(Body)});
                }
            }
            InputCv_.notify_one();
        }

        auto RunInputSender()
            -> void
        {
            // 提升输入线程优先级并消除 15.6ms 默认 Windows 定时器休眠：ACTION_MOVE 零等待立刻发包，
            // 仅在网卡发送期间自然合并最新坐标，实现真正零排队跟手拖动！
            (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
            while (!Stopping_.load(std::memory_order_acquire))
            {
                OutgoingCmd Cmd{};
                bool HaveCmd = false;
                {
                    std::unique_lock Lock(InputMtx_);
                    InputCv_.wait(Lock, [&]
                    {
                        return Stopping_.load(std::memory_order_acquire) || !InputQueue_.empty() || HasPendingMove_;
                    });
                    if (Stopping_.load(std::memory_order_acquire)) break;
                    if (!InputQueue_.empty())
                    {
                        Cmd = std::move(InputQueue_.front());
                        InputQueue_.pop_front();
                        HaveCmd = true;
                    }
                    else if (HasPendingMove_)
                    {
                        Cmd = {detail::MsgTouch, std::move(PendingMove_)};
                        HasPendingMove_ = false;
                        HaveCmd = true;
                    }
                }
                if (HaveCmd)
                {
                    (void)SendEncrypted(Cmd.Type, Cmd.Body);
                }
            }
        }

        auto Start(PhoneConnectOptions Opts)
            -> void
        {
            Stop();
            Options_ = std::move(Opts);
            Stopping_.store(false, std::memory_order_release);
            Active_.store(true, std::memory_order_release);
            MirrorSourceEdge_ = 0;
            TargetFpsSetting_ = 144; // 默认按设备最高刷新率（小米平板 144Hz / 一加 120Hz）
            AudioEnabled_ = true;
            Decoder_ = detail::CreatePhoneDecoder();
            AudioPlayer_ = detail::CreatePhoneAudioPlayer();

            auto Self = shared_from_this();
            detail::PhoneWindowCallbacks Cb;
            Cb.OnTouch = [Self](std::uint8_t Action, std::uint16_t Nx, std::uint16_t Ny)
            {
                if (Action == 0)
                {
                    Self->PressUntilMs_.store(GetTickCount64() + 95, std::memory_order_relaxed);
                }
                std::vector<std::uint8_t> Body{Action, 0,
                    static_cast<std::uint8_t>(Nx >> 8), static_cast<std::uint8_t>(Nx & 0xFFu),
                    static_cast<std::uint8_t>(Ny >> 8), static_cast<std::uint8_t>(Ny & 0xFFu)};
                Self->EnqueueControl(detail::MsgTouch, std::move(Body), Action == 2 /* ACTION_MOVE */);
            };
            Cb.OnScroll = [Self](std::uint16_t Nx, std::uint16_t Ny, std::int16_t DeltaY)
            {
                const auto Dy = static_cast<std::uint16_t>(DeltaY);
                std::vector<std::uint8_t> Body{
                    static_cast<std::uint8_t>(Nx >> 8), static_cast<std::uint8_t>(Nx & 0xFFu),
                    static_cast<std::uint8_t>(Ny >> 8), static_cast<std::uint8_t>(Ny & 0xFFu),
                    static_cast<std::uint8_t>(Dy >> 8), static_cast<std::uint8_t>(Dy & 0xFFu)};
                Self->EnqueueControl(detail::MsgScroll, std::move(Body));
            };
            Cb.OnKey = [Self](std::uint16_t KeyCode, std::uint8_t Action, std::uint8_t Meta)
            {
                std::vector<std::uint8_t> Body{static_cast<std::uint8_t>(KeyCode >> 8),
                    static_cast<std::uint8_t>(KeyCode & 0xFFu), Action, Meta};
                Self->EnqueueControl(detail::MsgKey, std::move(Body));
            };
            Cb.OnPasteText = [Self](std::string Text)
            {
                std::vector<std::uint8_t> Body(Text.begin(), Text.end());
                Self->EnqueueControl(detail::MsgText, std::move(Body));
            };
            Cb.OnTogglePower = [Self](bool ScreenOn)
            {
                Self->EnqueueControl(detail::MsgSetPower, {static_cast<std::uint8_t>(ScreenOn ? 1u : 0u)});
            };
            Cb.OnToggleDim = [Self](bool Enable)
            {
                Self->EnqueueControl(detail::MsgTemporaryDim, {static_cast<std::uint8_t>(Enable ? 1u : 0u)});
            };
            Cb.OnStreamConfig = [Self](std::uint16_t MaxDim, std::uint8_t Fps, std::uint32_t BitrateKbps)
            {
                Self->TargetFpsSetting_ = Fps;
                std::vector<std::uint8_t> Cfg{
                    static_cast<std::uint8_t>((MaxDim >> 8) & 0xFFu),
                    static_cast<std::uint8_t>(MaxDim & 0xFFu),
                    Fps,
                    static_cast<std::uint8_t>((BitrateKbps >> 16) & 0xFFu),
                    static_cast<std::uint8_t>((BitrateKbps >> 8) & 0xFFu),
                    static_cast<std::uint8_t>(BitrateKbps & 0xFFu),
                    1u, // HEVC preferred
                    0u, // keep current screen power state
                };
                Self->EnqueueControl(detail::MsgStartStream, std::move(Cfg));
            };
            Cb.OnVirtualDisplay = [Self](std::uint16_t W, std::uint16_t H, std::uint16_t Dpi,
                std::uint8_t Fps, std::uint32_t BitrateKbps)
            {
                Self->TargetFpsSetting_ = Fps;
                std::vector<std::uint8_t> Cfg{
                    static_cast<std::uint8_t>((W >> 8) & 0xFFu),
                    static_cast<std::uint8_t>(W & 0xFFu),
                    static_cast<std::uint8_t>((H >> 8) & 0xFFu),
                    static_cast<std::uint8_t>(H & 0xFFu),
                    static_cast<std::uint8_t>((Dpi >> 8) & 0xFFu),
                    static_cast<std::uint8_t>(Dpi & 0xFFu),
                    Fps,
                    static_cast<std::uint8_t>((BitrateKbps >> 16) & 0xFFu),
                    static_cast<std::uint8_t>((BitrateKbps >> 8) & 0xFFu),
                    static_cast<std::uint8_t>(BitrateKbps & 0xFFu),
                    1u, // HEVC preferred
                };
                Self->EnqueueControl(detail::MsgStartVirtualDisplay, std::move(Cfg));
            };
            Cb.OnResizeVirtualDisplay = [Self](std::uint16_t W, std::uint16_t H, std::uint16_t Dpi)
            {
                std::vector<std::uint8_t> Payload{
                    static_cast<std::uint8_t>((W >> 8) & 0xFFu),
                    static_cast<std::uint8_t>(W & 0xFFu),
                    static_cast<std::uint8_t>((H >> 8) & 0xFFu),
                    static_cast<std::uint8_t>(H & 0xFFu),
                    static_cast<std::uint8_t>((Dpi >> 8) & 0xFFu),
                    static_cast<std::uint8_t>(Dpi & 0xFFu),
                };
                Self->EnqueueControl(detail::MsgResizeVirtualDisplay, std::move(Payload));
            };
            Cb.OnToggleAudio = [Self](bool Enable)
            {
                Self->AudioEnabled_ = Enable;
                detail::SetPhoneAudioMuted(Self->AudioPlayer_, !Enable);
                Self->EnqueueControl(detail::MsgSetAudio, {static_cast<std::uint8_t>(Enable ? 1u : 0u)});
                // 窗口已同步更新静音状态。网络快照只能由接收线程读取，避免和画面切换并发。
            };
            Cb.OnRequestApps = [Self]
            {
                Self->EnqueueControl(detail::MsgListApps, {});
            };
            Cb.OnLaunchApp = [Self](std::string Component)
            {
                std::vector<std::uint8_t> Payload(Component.begin(), Component.end());
                Self->EnqueueControl(detail::MsgLaunchApp, std::move(Payload));
            };
            Cb.OnRequestKeyframe = [Self]
            {
                Self->EnqueueControl(detail::MsgKeyframe, {});
            };
            Cb.OnExpose = [Self] { detail::ExposePhoneDecoder(Self->Decoder_); };
            Cb.OnClosed = [Self]
            {
                Self->Stopping_.store(true, std::memory_order_release);
                Self->InputCv_.notify_all();
                Self->CloseSocket();
                if (Self->Options_.OnClosed)
                {
                    Self->Options_.OnClosed();
                }
            };

            const auto Title = Utf8ToWide(Options_.DisplayName.empty() ? Options_.PhoneName : Options_.DisplayName);
            Window_ = detail::CreatePhoneWindow(Title, Options_.DarkTheme, std::move(Cb));
            InputThread_ = std::thread([Self] { Self->RunInputSender(); });
            NetThread_ = std::thread([Self] { Self->RunNetwork(); });
        }

        auto CloseSocket()
            -> void
        {
            std::scoped_lock Lock(WriteMtx_);
            if (DirectSock_ != INVALID_SOCKET)
            {
                if (ChannelReady_)
                {
                    (void)SendEncryptedOn(DirectSock_, DirectWriteSeq_, detail::MsgStopStream, {});
                }
                shutdown(DirectSock_, SD_BOTH);
                closesocket(DirectSock_);
                DirectSock_ = INVALID_SOCKET;
            }
            if (Sock_ != INVALID_SOCKET)
            {
                if (ChannelReady_)
                {
                    (void)SendEncryptedOn(Sock_, WriteSeq_, detail::MsgStopStream, {});
                }
                ChannelReady_ = false;
                shutdown(Sock_, SD_BOTH);
                closesocket(Sock_);
                Sock_ = INVALID_SOCKET;
            }
        }

        auto ConnectDirectMedia(std::uint16_t DirectPort, std::span<const std::uint8_t> Token32,
            bool AllowUsb, bool& OutUsedUsb)
            -> SOCKET
        {
            OutUsedUsb = false;
            if (Token32.size() != 32 || DirectPort == 0) return INVALID_SOCKET;

            auto TryConnectEndpoint = [&](std::uint32_t HostOrderIpv4, std::uint16_t Port) -> SOCKET
            {
                for (int Attempt = 0; Attempt < 3; ++Attempt)
                {
                    if (Attempt > 0) Sleep(40);
                    SOCKET Ds = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                    if (Ds == INVALID_SOCKET) return INVALID_SOCKET;
                    const BOOL NoDelay = TRUE;
                    setsockopt(Ds, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&NoDelay), sizeof(NoDelay));
                    const int RcvBuf = 1024 * 1024;
                    const int SndBuf = 256 * 1024;
                    setsockopt(Ds, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&RcvBuf), sizeof(RcvBuf));
                    setsockopt(Ds, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&SndBuf), sizeof(SndBuf));
                    const int DscpEf = 0xB8;
                    setsockopt(Ds, IPPROTO_IP, IP_TOS, reinterpret_cast<const char*>(&DscpEf), sizeof(DscpEf));
                    const DWORD SetupTimeout = 1500;
                    setsockopt(Ds, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&SetupTimeout), sizeof(SetupTimeout));
                    setsockopt(Ds, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&SetupTimeout), sizeof(SetupTimeout));

                    sockaddr_in Addr{};
                    Addr.sin_family = AF_INET;
                    Addr.sin_port = htons(Port);
                    Addr.sin_addr.S_un.S_addr = htonl(HostOrderIpv4);
                    if (connect(Ds, reinterpret_cast<const sockaddr*>(&Addr), sizeof(Addr)) != 0)
                    {
                        closesocket(Ds);
                        continue;
                    }
                    std::uint8_t Ack = 0xFF;
                    if (!SendAll(Ds, Token32.data(), Token32.size()) || !RecvAll(Ds, &Ack, 1) || Ack != 0)
                    {
                        closesocket(Ds);
                        continue;
                    }
                    const DWORD StreamTimeout = 500;
                    setsockopt(Ds, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&StreamTimeout), sizeof(StreamTimeout));
                    return Ds;
                }
                return INVALID_SOCKET;
            };

            // 默认走已建立控制连接的局域网。仅在媒体端口不可用或显式选择时使用 ADB。
            const bool UsbFirst = AllowUsb && GetEnvironmentVariableW(L"LR_PHONE_USB_FIRST", nullptr, 0) != 0;
            if (!UsbFirst)
            {
                const SOCKET Lan = TryConnectEndpoint(Options_.Address.Value, DirectPort);
                if (Lan != INVALID_SOCKET || !AllowUsb)
                {
                    return Lan;
                }
            }
            if (AllowUsb)
            {
                auto Tunnel = detail::TryForwardUsbDirectPort(Options_.Address.Str(), Options_.PhoneName, DirectPort);
                if (Tunnel.LocalPort > 0)
                {
                    const SOCKET UsbSock = TryConnectEndpoint(0x7F000001u, Tunnel.LocalPort);
                    if (UsbSock != INVALID_SOCKET)
                    {
                        UsbTunnel_ = std::move(Tunnel);
                        OutUsedUsb = true;
                        return UsbSock;
                    }
                    detail::RemoveUsbDirectForward(Tunnel);
                }
            }
            return UsbFirst ? TryConnectEndpoint(Options_.Address.Value, DirectPort) : INVALID_SOCKET;
        }

        auto Stop()
            -> void
        {
            Stopping_.store(true, std::memory_order_release);
            InputCv_.notify_all();
            CloseSocket();
            if (InputThread_.joinable() && InputThread_.get_id() != std::this_thread::get_id())
            {
                InputThread_.join();
            }
            if (NetThread_.joinable() && NetThread_.get_id() != std::this_thread::get_id())
            {
                NetThread_.join();
            }
            {
                std::scoped_lock Lock(InputMtx_);
                InputQueue_.clear();
                HasPendingMove_ = false;
            }
            detail::StopPhoneAudioPlayer(AudioPlayer_);
            AudioPlayer_.reset();
            detail::StopPhoneDecoder(Decoder_);
            Decoder_.reset();
            detail::ClosePhoneWindow(Window_);
            Window_.reset();
            Active_.store(false, std::memory_order_release);
        }

        auto PushUiState(std::wstring StatusText, std::string CallbackStatus = {})
            -> void
        {
            detail::PhoneTelemetry T;
            T.StatusText = std::move(StatusText);
            T.VideoWidth = VideoW_;
            T.VideoHeight = VideoH_;
            T.Fps = LiveFps_;
            T.PresentFps = PresentFps_;
            T.BitrateMbps = LiveMbps_;
            T.RttMs = LastRttMs_;
            T.IsHevc = IsHevc_;
            T.Connected = Connected_;
            T.ScreenOff = ScreenOff_;
            T.CanScreenOff = CanScreenOff_;
            T.CanDim = CanDim_;
            T.Dim = Dim_;
            T.UsbFastPath = UsbFastPath_;
            T.UdpActive = UdpActive_;
            T.UdpRepairs = UdpRepairs_;
            T.UdpLosses = UdpLosses_;
            T.VirtualDisplayActive = VirtualDisplayActive_;
            T.AudioEnabled = AudioEnabled_;
            T.MirrorSourceEdge = MirrorSourceEdge_;
            T.TargetFpsSetting = TargetFpsSetting_;
            detail::UpdatePhoneWindowState(Window_, std::move(T));
            if (!CallbackStatus.empty() && Options_.OnStatus)
            {
                Options_.OnStatus(std::move(CallbackStatus));
            }
        }

        // UDP 仅承载媒体。可靠通道仍按原有顺序读取配置、切换标记与控制回复。
        auto ReadStream(SOCKET ActiveRxSock, std::uint64_t& ReadSeq, Bytes& Cipher, Bytes& PlainBuf)
            -> bool
        {
            std::uint8_t Header[4]{};
            const int Got = recv(ActiveRxSock, reinterpret_cast<char*>(Header), 4, MSG_WAITALL);
            if (Got == SOCKET_ERROR && WSAGetLastError() == WSAETIMEDOUT)
            {
                PlainBuf.clear();
                return true;
            }
            if (Got != 4) return false;
            const auto FrameLen = (unsigned(Header[0]) << 24) | (unsigned(Header[1]) << 16) |
                (unsigned(Header[2]) << 8) | Header[3];
            if (FrameLen < 17 || FrameLen > 8u * 1024u * 1024u) return false;
            Cipher.resize(FrameLen);
            if (!RecvAll(ActiveRxSock, Cipher.data(), Cipher.size())) return false;
            (void)detail::DecryptGcmFrameInto(KeyS2C_, ReadSeq++, Cipher, PlainBuf);
            return true;
        }

        auto RunNetwork()
            -> void
        {
            (void)timeBeginPeriod(1);
            struct ScopedTimerEnd { ~ScopedTimerEnd() { (void)timeEndPeriod(1); } } TimerGuard;
            (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
            WSADATA Wsa{};
            if (WSAStartup(MAKEWORD(2, 2), &Wsa) != 0)
            {
                PushUiState(L"网络初始化失败");
                Active_.store(false, std::memory_order_release);
                return;
            }
            struct SocketRuntime { ~SocketRuntime() { WSACleanup(); } } Runtime;
            const bool LogStats = GetEnvironmentVariableW(L"LR_PHONE_STATS_LOG", nullptr, 0) > 0;
            bool AllowUsb = GetEnvironmentVariableW(L"LR_PHONE_NO_USB", nullptr, 0) == 0;

            for (int Attempt = 0; Attempt < 2 && !Stopping_.load(std::memory_order_acquire); ++Attempt)
            {
            UdpActive_ = false;
            UdpRepairs_ = UdpLosses_ = 0;
            SOCKET Sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (Sock == INVALID_SOCKET)
            {
                PushUiState(L"创建网络连接失败", "创建网络连接失败");
                break;
            }
            const BOOL NoDelay = TRUE;
            setsockopt(Sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&NoDelay), sizeof(NoDelay));
            const int RcvBuf = 512 * 1024, SndBuf = 256 * 1024;
            setsockopt(Sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&RcvBuf), sizeof(RcvBuf));
            setsockopt(Sock, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&SndBuf), sizeof(SndBuf));
            const DWORD HandshakeTimeoutMs = 35000;
            setsockopt(Sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&HandshakeTimeoutMs), sizeof(HandshakeTimeoutMs));
            setsockopt(Sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&HandshakeTimeoutMs), sizeof(HandshakeTimeoutMs));

            sockaddr_in Addr{};
            Addr.sin_family = AF_INET;
            Addr.sin_port = htons(Options_.Port);
            Addr.sin_addr.S_un.S_addr = htonl(Options_.Address.Value);

            Connected_ = false;
            PushUiState(Attempt == 0 ? (L"正在连接 " + Utf8ToWide(Options_.Address.Str()) + L"…")
                : L"USB 已断开，无缝切换 Wi-Fi 直连…");
            if (connect(Sock, reinterpret_cast<const sockaddr*>(&Addr), sizeof(Addr)) != 0)
            {
                closesocket(Sock);
                PushUiState(L"无法连接手机，请确认手机已开启「允许电脑远控」且在同一局域网。", "连接手机失败");
                break;
            }
            {
                std::scoped_lock Lock(WriteMtx_);
                Sock_ = Sock;
                ChannelReady_ = false;
                WriteSeq_ = 0;
            }

            try
            {
                std::uint8_t Hello[134]{};
                if (!RecvAll(Sock, Hello, sizeof(Hello)) ||
                    std::memcmp(Hello, detail::HelloMagic.data(), 4) != 0 ||
                    Hello[4] != detail::ProtocolVersion)
                {
                    throw std::runtime_error("手机协议握手失败");
                }
                Digest ServerFp{};
                detail::Key32 ServerNonce{};
                detail::EcPub65 ServerPub{};
                std::memcpy(ServerFp.data(), Hello + 5, 32);
                std::memcpy(ServerNonce.data(), Hello + 37, 32);
                std::memcpy(ServerPub.data(), Hello + 69, 65);

                detail::EphemeralEcdh Ecdh;
                const auto ClientPub = Ecdh.PublicKey();
                const auto ClientNonce = detail::Random32();
                const bool HasAccount = Options_.AccountLanSecret.has_value();
                const auto AuthMode = HasAccount ? detail::AuthModeAccount : detail::AuthModeLanShare;
                const auto Proof = HasAccount
                    ? detail::ComputePhoneAccountProof(*Options_.AccountLanSecret, Options_.ClientFingerprint,
                          ServerFp, ServerNonce, ClientNonce)
                    : detail::Key32{};

                std::string CleanPc = Options_.ClientName.empty() ? "Windows PC" : Options_.ClientName;
                if (CleanPc.size() > 120) CleanPc.resize(120);
                std::vector<std::uint8_t> Auth;
                Auth.reserve(32 + 32 + 65 + 1 + 32 + 1 + 2 + CleanPc.size());
                Auth.insert(Auth.end(), Options_.ClientFingerprint.begin(), Options_.ClientFingerprint.end());
                Auth.insert(Auth.end(), ClientNonce.begin(), ClientNonce.end());
                Auth.insert(Auth.end(), ClientPub.begin(), ClientPub.end());
                Auth.push_back(AuthMode);
                Auth.insert(Auth.end(), Proof.begin(), Proof.end());
                // 位 1 请求首帧即使用自动档。旧手机仅解析位 0，仍可在首帧后调整。
                Auth.push_back(Options_.StartScreenOff ? 3u : 2u);
                Auth.push_back(static_cast<std::uint8_t>((CleanPc.size() >> 8) & 0xFFu));
                Auth.push_back(static_cast<std::uint8_t>(CleanPc.size() & 0xFFu));
                Auth.insert(Auth.end(), CleanPc.begin(), CleanPc.end());

                if (!SendAll(Sock, Auth.data(), Auth.size()))
                {
                    throw std::runtime_error("发送认证报文失败");
                }
                PushUiState(HasAccount ? L"正在验证同账号身份…" : L"等待手机端核对 IP 并确认允许…");

                std::uint8_t Reply[6]{};
                if (!RecvAll(Sock, Reply, sizeof(Reply)))
                {
                    throw std::runtime_error("手机端未响应或已关闭连接");
                }
                const auto Status = Reply[0];
                if (Status == detail::StatusBusy)
                {
                    throw std::runtime_error("手机当前正被另一台电脑控制（仅支持单主控独占）");
                }
                if (Status == detail::StatusDenied || Status == detail::StatusTimeout)
                {
                    throw std::runtime_error("手机端拒绝了此次局域网远控请求");
                }
                if (Status == detail::StatusDaemonMissing)
                {
                    throw std::runtime_error("手机端真息屏引擎尚未激活，请先插 USB 点击「一键激活此手机」");
                }
                if (Status != detail::StatusOk)
                {
                    throw std::runtime_error("手机端拒绝连接");
                }

                VideoW_ = (static_cast<unsigned>(Reply[1]) << 8) | Reply[2];
                VideoH_ = (static_cast<unsigned>(Reply[3]) << 8) | Reply[4];
                const auto NativeEdge = std::max(VideoW_, VideoH_);
                CanScreenOff_ = Reply[5] != 0;

                const auto Shared = Ecdh.DeriveSharedSecret(ServerPub);
                const auto [C2S, S2C] = detail::DeriveDirectionalKeys(Shared, ServerNonce, ClientNonce);
                {
                    std::scoped_lock Lock(WriteMtx_);
                    KeyC2S_ = C2S;
                    KeyS2C_ = S2C;
                    WriteSeq_ = 0;
                    ChannelReady_ = true;
                }

                const DWORD StreamTimeoutMs = 500;
                setsockopt(Sock, SOL_SOCKET, SO_RCVTIMEO,
                    reinterpret_cast<const char*>(&StreamTimeoutMs), sizeof(StreamTimeoutMs));

                MirrorSourceEdge_ = 0;
                Dim_ = false;
                CanDim_ = false;
                LiveFps_ = 0;
                PresentFps_ = -1;
                LiveMbps_ = 0;
                LastRttMs_ = -1;
                Connected_ = true;
                PushUiState(L"已连接 · 建立直连零拷贝视频通道…");
                SOCKET ActiveRxSock = Sock;
                std::uint64_t ReadSeq = 0;
                auto NextPing = std::chrono::steady_clock::now();
                auto NextControlKeepalive = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
                auto PingSentAt = std::chrono::steady_clock::now();
                bool PingPending = false;
                auto StatsWindowStart = std::chrono::steady_clock::now();
                unsigned FramesInWindow = 0;
                detail::PhoneUdp Udp([this](std::uint8_t Action)
                {
                    EnqueueControl(detail::MsgMediaPath, {Action});
                });
                bool RequireSync = false;
                auto NextSync = std::chrono::steady_clock::now();
                bool RequestUdp = false;
                detail::PhoneFrameLag Lag;
                std::int64_t PeakLagUs = 0;
                unsigned AudioPktsInWindow = 0;
                std::uint64_t BytesInWindow = 0;
                std::vector<std::uint8_t> Cipher;
                Cipher.reserve(256 * 1024);
                Bytes PlainBuf;
                PlainBuf.reserve(256 * 1024);

                while (!Stopping_.load(std::memory_order_acquire))
                {
                    const auto Now = std::chrono::steady_clock::now();
                    if (Now >= NextPing)
                    {
                        NextPing = Now + std::chrono::seconds(1);
                        PingSentAt = Now;
                        PingPending = true;
                        if (!SendEncrypted(detail::MsgPing, {}))
                        {
                            if (LogStats) std::fprintf(stderr, "[PHONE-LINK] ping failed\n");
                            break;
                        }
                    }
                    if (ActiveRxSock != Sock && Now >= NextControlKeepalive)
                    {
                        NextControlKeepalive = Now + std::chrono::milliseconds(1500);
                        if (!SendControlKeepalive())
                        {
                            if (LogStats) std::fprintf(stderr, "[PHONE-LINK] app channel closed\n");
                            break;
                        }
                    }

                    const auto Ready = Udp.Poll(ActiveRxSock, PlainBuf);
                    if (Ready == detail::PhoneUdp::Result::Closed) break;
                    if (Ready == detail::PhoneUdp::Result::Again) continue;
                    if (Ready == detail::PhoneUdp::Result::Tcp)
                    {
                        if (!ReadStream(ActiveRxSock, ReadSeq, Cipher, PlainBuf)) break;
                        if (PlainBuf.empty()) continue;
                    }
                    else
                    {
                        UdpRepairs_ = Udp.Repairs();
                        UdpLosses_ = Udp.Losses();
                    }
                    std::uint8_t Type = PlainBuf.front();
                    auto Body = std::span<const std::uint8_t>(PlainBuf).subspan(1);
                    if (Type == detail::MsgMediaPath && ActiveRxSock != Sock && !UsbFastPath_)
                    {
                        Udp.Control(ActiveRxSock, Body);
                        if (UdpActive_ != Udp.Active())
                        {
                            UdpActive_ = Udp.Active();
                            RequireSync = true;
                            Lag = {};
                            PeakLagUs = 0;
                            FramesInWindow = AudioPktsInWindow = 0;
                            BytesInWindow = 0;
                            (void)detail::TakePhonePresents(Decoder_);
                            StatsWindowStart = std::chrono::steady_clock::now();
                            PushUiState(UdpActive_ ? L"局域网 UDP" : L"局域网 TCP");
                            if (LogStats) std::fprintf(stderr, "[PHONE-LINK] media=%s\n", UdpActive_ ? "UDP" : "TCP");
                        }
                        continue;
                    }
                    if (Type == detail::MsgVideoBundle && Ready == detail::PhoneUdp::Result::Media)
                    {
                        if (Body.size() < 4) continue;
                        const unsigned Size = (unsigned(Body[0]) << 24) | (unsigned(Body[1]) << 16) |
                            (unsigned(Body[2]) << 8) | Body[3];
                        if (Size <= 14 || Size > Body.size() - 4 || Body.size() - 4 - Size <= 14) continue;
                        const auto Config = Body.subspan(4, Size);
                        Body = Body.subspan(4 + Size);
                        if (!(Config[0] & 1) || !(Body[0] & 2) || (Config[0] & 4) != (Body[0] & 4) ||
                            !std::equal(Config.begin()+1, Config.begin()+5, Body.begin()+1)) continue;
                        (void)detail::PushPhoneDecoderFrame(Decoder_, detail::PhoneWindowRenderHwnd(Window_),
                            (Body[0] & 4) != 0, true, Body[1]*256u+Body[2], Body[3]*256u+Body[4], 0,
                            Config.subspan(14), detail::PhonePacing::Normal, false);
                        Type = detail::MsgVideoFrame;
                    }
                    if (Type == detail::MsgDirectEndpoint && Body.size() >= 34 && ActiveRxSock == Sock)
                    {
                        const std::uint16_t DirectPort =
                            static_cast<std::uint16_t>((static_cast<unsigned>(Body[0]) << 8) | Body[1]);
                        bool UsedUsb = false;
                        const SOCKET Ds = ConnectDirectMedia(DirectPort,
                            std::span<const std::uint8_t>(Body.data() + 2, 32), AllowUsb, UsedUsb);
                        if (Ds != INVALID_SOCKET)
                        {
                            {
                                std::scoped_lock Lock(WriteMtx_);
                                DirectSock_ = Ds;
                                DirectWriteSeq_ = 0;
                            }
                            UsbFastPath_ = UsedUsb;
                            ActiveRxSock = Ds;
                            RequestUdp = !UsedUsb && !GetEnvironmentVariableW(L"LR_PHONE_TCP_ONLY", nullptr, 0);
                            ReadSeq = 0;
                            PingPending = false;
                            NextPing = std::chrono::steady_clock::now();
                            NextControlKeepalive = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
                            continue;
                        }
                        // 兜底：若直连端口被路由器隔离，回退至 45865 通道启动流
                        const std::uint8_t FallbackCfg[8]{0, 0, 144, (36000 >> 16) & 0xFF,
                            (36000 >> 8) & 0xFF, 36000 & 0xFF, 1,
                            static_cast<std::uint8_t>(Options_.StartScreenOff ? 1 : 0)};
                        (void)SendEncrypted(detail::MsgStartStream, FallbackCfg);
                        continue;
                    }
                    if (Type == detail::MsgVideoFrame && Body.size() > 14)
                    {
                        const std::uint8_t Flags = Body[0];
                        const bool IsConfig = (Flags & 1u) != 0;
                        if (RequireSync && !IsConfig)
                        {
                            if (!(Flags & 2))
                            {
                                if (Now >= NextSync)
                                {
                                    EnqueueControl(detail::MsgKeyframe, {});
                                    NextSync = Now + std::chrono::milliseconds(250);
                                }
                                continue;
                            }
                            RequireSync = false;
                        }
                        const bool IsHevc = (Flags & 4u) != 0;
                        const bool ScreenOffNow = (Flags & 8u) != 0;
                        const bool VirtualNow = (Flags & 16u) != 0;
                        const bool Dim = (Flags & 32u) != 0;
                        const bool CanDim = (Flags & 64u) != 0;
                        const unsigned Fw = (static_cast<unsigned>(Body[1]) << 8) | Body[2];
                        const unsigned Fh = (static_cast<unsigned>(Body[3]) << 8) | Body[4];
                        std::uint64_t PtsUs = 0;
                        for (int i = 0; i < 8; ++i)
                        {
                            PtsUs = (PtsUs << 8) | Body[6 + i];
                        }
                        const bool FirstMirror = !VirtualNow && !IsConfig && MirrorSourceEdge_ == 0;
                        if (FirstMirror)
                        {
                            MirrorSourceEdge_ = std::max(NativeEdge, std::max(Fw, Fh));
                        }
                        if (IsConfig)
                        {
                            Lag = {};
                            PeakLagUs = 0;
                            (void)detail::TakePhonePresents(Decoder_);
                            StatsWindowStart = std::chrono::steady_clock::now();
                            FramesInWindow = 0;
                            BytesInWindow = 0;
                            AudioPktsInWindow = 0;
                        }
                        else if (LogStats)
                        {
                            const auto Arrival = std::chrono::steady_clock::now().time_since_epoch();
                            const auto ArrivalUs = std::chrono::duration_cast<std::chrono::microseconds>(Arrival).count();
                            PeakLagUs = std::max(PeakLagUs, Lag.Observe(PtsUs, ArrivalUs));
                        }
                        const bool StateChanged = FirstMirror || Fw != VideoW_ || Fh != VideoH_ ||
                            ScreenOffNow != ScreenOff_ || IsHevc != IsHevc_ ||
                            VirtualNow != VirtualDisplayActive_ || CanDim != CanDim_ || Dim != Dim_;
                        CanDim_ = CanDim;
                        Dim_ = Dim;
                        VideoW_ = Fw;
                        VideoH_ = Fh;
                        ScreenOff_ = ScreenOffNow;
                        IsHevc_ = IsHevc;
                        VirtualDisplayActive_ = VirtualNow;
                        const bool Press = GetTickCount64() < PressUntilMs_.load(std::memory_order_relaxed);
                        const auto Pacing = Press ? detail::PhonePacing::Press :
                            (ScreenOffNow ? detail::PhonePacing::PanelOff : detail::PhonePacing::Normal);
                        if (!detail::PushPhoneDecoderFrame(Decoder_, detail::PhoneWindowRenderHwnd(Window_),
                                IsHevc, IsConfig, Fw, Fh, PtsUs, Body.subspan(14), Pacing, (Flags & 2) != 0))
                        {
                            RequireSync = true;
                            if (Now >= NextSync)
                            {
                                EnqueueControl(detail::MsgKeyframe, {});
                                NextSync = Now + std::chrono::milliseconds(250);
                            }
                            if (LogStats) std::fprintf(stderr, "[PHONE-DEC] backlog, awaiting sync\n");
                            continue;
                        }
                        // 初始化 DXGI 时接收线程可能停数百毫秒，暖机后再切换，避免 UDP 收包缓冲溢出。
                        if (RequestUdp && !IsConfig)
                        {
                            RequestUdp = false;
                            EnqueueControl(detail::MsgMediaPath, {1});
                        }
                        if (!IsConfig)
                        {
                            ++FramesInWindow;
                        }
                        BytesInWindow += Body.size();
                        const auto ElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - StatsWindowStart).count();
                        if (StateChanged || ElapsedMs >= 500)
                        {
                            if (ElapsedMs >= 500)
                            {
                                const int Presents = detail::TakePhonePresents(Decoder_);
                                PresentFps_ = Presents < 0 ? -1.0 : Presents * 1000.0 / static_cast<double>(ElapsedMs);
                                LiveFps_ = FramesInWindow * 1000.0 / static_cast<double>(ElapsedMs);
                                LiveMbps_ = (BytesInWindow * 8.0) / (static_cast<double>(ElapsedMs) * 1000.0);
                                if (LogStats)
                                {
                                    std::fprintf(stderr, "[PHONE-STATS] fps=%.1f mbps=%.1f rtt=%dms path=%s "
                                        "codec=%s mode=%s audioPkts=%u %ux%u peakLag=%.1fms presentFps=%.1f panel=%s\n",
                                        LiveFps_, LiveMbps_, LastRttMs_, UsbFastPath_ ? "USB" : UdpActive_ ? "UDP" : "TCP",
                                        IsHevc_ ? "HEVC" : "H264", VirtualDisplayActive_ ? "VIRTUAL" : "MIRROR",
                                        AudioPktsInWindow, VideoW_, VideoH_, PeakLagUs / 1000.0, PresentFps_,
                                        ScreenOff_ ? "off" : (Dim_ ? "dim" : "on"));
                                    if (Udp.Active())
                                    {
                                        std::fprintf(stderr, "[PHONE-UDP] recovered=%u missing=%u\n",
                                            Udp.Repairs(), Udp.Losses());
                                    }
                                    PeakLagUs = 0;
                                }
                                FramesInWindow = 0;
                                AudioPktsInWindow = 0;
                                BytesInWindow = 0;
                                StatsWindowStart = std::chrono::steady_clock::now();
                            }
                            PushUiState(VirtualDisplayActive_ ? L"独立虚拟屏" : (ScreenOff_ ? L"真息屏中" : L"亮屏中"));
                        }
                    }
                    else if (Type == detail::MsgAudioFrame && Body.size() > 3)
                    {
                        const auto SampleRate = static_cast<std::uint16_t>(
                            (static_cast<unsigned>(Body[0]) << 8) | Body[1]);
                        const auto Channels = Body[2];
                        detail::PushPhoneAudioPcm(AudioPlayer_, SampleRate, Channels,
                            std::span<const std::uint8_t>(Body.data() + 3, Body.size() - 3));
                        ++AudioPktsInWindow;
                        BytesInWindow += Body.size();
                    }
                    else if (Type == detail::MsgAppList)
                    {
                        std::vector<detail::PhoneAppEntry> Apps;
                        std::string_view Sv(reinterpret_cast<const char*>(Body.data()), Body.size());
                        std::size_t Pos = 0;
                        while (Pos < Sv.size())
                        {
                            const std::size_t End = Sv.find('\n', Pos);
                            const std::string_view Line = End == std::string_view::npos
                                ? Sv.substr(Pos) : Sv.substr(Pos, End - Pos);
                            Pos = End == std::string_view::npos ? Sv.size() : End + 1;
                            const std::size_t T1 = Line.find('\t');
                            if (T1 == std::string_view::npos) continue;
                            const std::size_t T2 = Line.find('\t', T1 + 1);
                            if (T2 == std::string_view::npos) continue;
                            Apps.push_back({
                                std::string(Line.substr(0, T1)),
                                std::string(Line.substr(T1 + 1, T2 - T1 - 1)),
                                std::string(Line.substr(T2 + 1))
                            });
                        }
                        detail::UpdatePhoneAppList(Window_, std::move(Apps));
                    }
                    else if (Type == detail::MsgPong && !Body.empty())
                    {
                        if (PingPending)
                        {
                            PingPending = false;
                            const auto Rtt = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - PingSentAt).count();
                            LastRttMs_ = static_cast<int>(std::max<long long>(1, Rtt));
                        }
                        ScreenOff_ = Body[0] != 0;
                        PushUiState(ScreenOff_ ? L"真息屏中" : L"亮屏中");
                    }
                    else if (Type == detail::MsgError && !Body.empty())
                    {
                        const std::string ErrMsg(reinterpret_cast<const char*>(Body.data()), Body.size());
                        PushUiState(L"手机端异常：" + Utf8ToWide(ErrMsg), ErrMsg);
                    }
                }
                Connected_ = false;
                if (UsbFastPath_ && Attempt == 0 && !Stopping_.load(std::memory_order_acquire))
                {
                    CloseSocket();
                    detail::RemoveUsbDirectForward(UsbTunnel_);
                    UsbTunnel_ = {};
                    UsbFastPath_ = false;
                    AllowUsb = false;
                    Sleep(150);
                    continue;
                }
                if (!Stopping_.load(std::memory_order_acquire))
                {
                    PushUiState(L"手机远控已断开");
                }
            }
            catch (const std::exception& Err)
            {
                Connected_ = false;
                if (!Stopping_.load(std::memory_order_acquire))
                {
                    PushUiState(Utf8ToWide(Err.what()), Err.what());
                }
            }
            break;
            }
            CloseSocket();
            detail::RemoveUsbDirectForward(UsbTunnel_);
            UsbTunnel_ = {};
            UsbFastPath_ = false;
            detail::StopPhoneAudioPlayer(AudioPlayer_);
            detail::StopPhoneDecoder(Decoder_);
            Active_.store(false, std::memory_order_release);
        }

        PhoneConnectOptions Options_;
        std::shared_ptr<detail::PhoneVideoDecoder> Decoder_;
        std::shared_ptr<detail::PhoneAudioPlayer> AudioPlayer_;
        std::shared_ptr<detail::PhoneWindow> Window_;
        std::thread NetThread_;
        std::thread InputThread_;
        std::atomic<std::uint64_t> PressUntilMs_{0};
        std::atomic_bool Stopping_{false};
        std::atomic_bool Active_{false};

        std::mutex InputMtx_;
        std::condition_variable InputCv_;
        std::deque<OutgoingCmd> InputQueue_;
        std::vector<std::uint8_t> PendingMove_;
        bool HasPendingMove_ = false;

        std::mutex WriteMtx_;
        SOCKET Sock_ = INVALID_SOCKET;
        SOCKET DirectSock_ = INVALID_SOCKET;
        bool ChannelReady_ = false;
        detail::Key32 KeyC2S_{};
        detail::Key32 KeyS2C_{};
        std::uint64_t WriteSeq_ = 0;
        std::uint64_t DirectWriteSeq_ = 0;

        unsigned VideoW_ = 0;
        unsigned VideoH_ = 0;
        double LiveFps_ = 0.0;
        double PresentFps_ = -1.0;
        double LiveMbps_ = 0.0;
        int LastRttMs_ = -1;
        bool IsHevc_ = true;
        bool Connected_ = false;
        bool ScreenOff_ = false;
        bool CanScreenOff_ = false;
        bool CanDim_ = false;
        bool Dim_ = false;
        bool UsbFastPath_ = false;
        std::atomic_bool UdpActive_{false};
        std::atomic_uint UdpRepairs_{0};
        std::atomic_uint UdpLosses_{0};
        bool VirtualDisplayActive_ = false;
        std::atomic_bool AudioEnabled_{true};
        detail::UsbForwardTunnel UsbTunnel_;
        unsigned MirrorSourceEdge_ = 0;
        std::atomic<std::uint8_t> TargetFpsSetting_{144};
    };

    PhoneController::PhoneController()
        : Impl_(std::make_shared<State>())
    {
    }

    PhoneController::~PhoneController()
    {
        if (Impl_)
        {
            Impl_->Stop();
        }
    }

    auto PhoneController::Connect(PhoneConnectOptions Options)
        -> void
    {
        Impl_->Start(std::move(Options));
    }

    auto PhoneController::Disconnect()
        -> void
    {
        Impl_->Stop();
    }

    auto PhoneController::Active() const
        -> bool
    {
        return Impl_ && Impl_->Active_.load(std::memory_order_acquire);
    }
} // namespace lr::phone
