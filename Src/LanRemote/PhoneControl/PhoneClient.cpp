#include <LanRemote/PhoneControl/PhoneControl.hpp>
#include "PhoneWire.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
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
    } // namespace

    struct PhoneController::State : std::enable_shared_from_this<State>
    {
        ~State()
        {
            Stop();
        }

        auto SendEncrypted(std::uint8_t Type, std::span<const std::uint8_t> Payload)
            -> bool
        {
            std::scoped_lock Lock(WriteMtx_);
            if (Sock_ == INVALID_SOCKET || !ChannelReady_)
            {
                return false;
            }
            try
            {
                const auto Cipher = detail::EncryptGcmFrame(KeyC2S_, WriteSeq_++, Type, Payload);
                const auto Len = static_cast<std::uint32_t>(Cipher.size());
                std::uint8_t LenBe[4]{
                    static_cast<std::uint8_t>((Len >> 24) & 0xFFu),
                    static_cast<std::uint8_t>((Len >> 16) & 0xFFu),
                    static_cast<std::uint8_t>((Len >> 8) & 0xFFu),
                    static_cast<std::uint8_t>(Len & 0xFFu),
                };
                return SendAll(Sock_, LenBe, 4) && SendAll(Sock_, Cipher.data(), Cipher.size());
            }
            catch (...)
            {
                return false;
            }
        }

        auto Start(PhoneConnectOptions Opts)
            -> void
        {
            Stop();
            Options_ = std::move(Opts);
            Stopping_.store(false, std::memory_order_release);
            Active_.store(true, std::memory_order_release);
            Decoder_ = detail::CreatePhoneDecoder();

            auto Self = shared_from_this();
            detail::PhoneWindowCallbacks Cb;
            Cb.OnTouch = [Self](std::uint8_t Action, std::uint16_t Nx, std::uint16_t Ny)
            {
                const std::uint8_t Body[6]{Action, 0,
                    static_cast<std::uint8_t>(Nx >> 8), static_cast<std::uint8_t>(Nx & 0xFFu),
                    static_cast<std::uint8_t>(Ny >> 8), static_cast<std::uint8_t>(Ny & 0xFFu)};
                (void)Self->SendEncrypted(detail::MsgTouch, Body);
            };
            Cb.OnScroll = [Self](std::uint16_t Nx, std::uint16_t Ny, std::int16_t DeltaY)
            {
                const auto Dy = static_cast<std::uint16_t>(DeltaY);
                const std::uint8_t Body[6]{
                    static_cast<std::uint8_t>(Nx >> 8), static_cast<std::uint8_t>(Nx & 0xFFu),
                    static_cast<std::uint8_t>(Ny >> 8), static_cast<std::uint8_t>(Ny & 0xFFu),
                    static_cast<std::uint8_t>(Dy >> 8), static_cast<std::uint8_t>(Dy & 0xFFu)};
                (void)Self->SendEncrypted(detail::MsgScroll, Body);
            };
            Cb.OnKey = [Self](std::uint16_t KeyCode, std::uint8_t Action, std::uint8_t Meta)
            {
                const std::uint8_t Body[4]{static_cast<std::uint8_t>(KeyCode >> 8),
                    static_cast<std::uint8_t>(KeyCode & 0xFFu), Action, Meta};
                (void)Self->SendEncrypted(detail::MsgKey, Body);
            };
            Cb.OnPasteText = [Self](std::string Text)
            {
                (void)Self->SendEncrypted(detail::MsgText,
                    {reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()});
            };
            Cb.OnTogglePower = [Self](bool ScreenOn)
            {
                const std::uint8_t Body[1]{static_cast<std::uint8_t>(ScreenOn ? 1u : 0u)};
                (void)Self->SendEncrypted(detail::MsgSetPower, Body);
            };
            Cb.OnExpose = [Self] { detail::ExposePhoneDecoder(Self->Decoder_); };
            Cb.OnClosed = [Self]
            {
                Self->Stopping_.store(true, std::memory_order_release);
                Self->CloseSocket();
                if (Self->Options_.OnClosed)
                {
                    Self->Options_.OnClosed();
                }
            };

            const std::wstring Title = L"LanRemote 手机远控 · " + Utf8ToWide(Options_.PhoneName) +
                L" (" + Utf8ToWide(Options_.Address.Str()) + L")";
            Window_ = detail::CreatePhoneWindow(Title, Options_.DarkTheme, std::move(Cb));
            NetThread_ = std::thread([Self] { Self->RunNetwork(); });
        }

        auto CloseSocket()
            -> void
        {
            std::scoped_lock Lock(WriteMtx_);
            if (Sock_ != INVALID_SOCKET)
            {
                if (ChannelReady_)
                {
                    try
                    {
                        const auto Cipher = detail::EncryptGcmFrame(KeyC2S_, WriteSeq_++, detail::MsgStopStream, {});
                        const auto Len = static_cast<std::uint32_t>(Cipher.size());
                        std::uint8_t LenBe[4]{static_cast<std::uint8_t>((Len >> 24) & 0xFFu),
                            static_cast<std::uint8_t>((Len >> 16) & 0xFFu),
                            static_cast<std::uint8_t>((Len >> 8) & 0xFFu),
                            static_cast<std::uint8_t>(Len & 0xFFu)};
                        (void)SendAll(Sock_, LenBe, 4);
                        (void)SendAll(Sock_, Cipher.data(), Cipher.size());
                    }
                    catch (...)
                    {
                    }
                }
                ChannelReady_ = false;
                shutdown(Sock_, SD_BOTH);
                closesocket(Sock_);
                Sock_ = INVALID_SOCKET;
            }
        }

        auto Stop()
            -> void
        {
            Stopping_.store(true, std::memory_order_release);
            CloseSocket();
            if (NetThread_.joinable() && NetThread_.get_id() != std::this_thread::get_id())
            {
                NetThread_.join();
            }
            detail::StopPhoneDecoder(Decoder_);
            Decoder_.reset();
            detail::ClosePhoneWindow(Window_);
            Window_.reset();
            Active_.store(false, std::memory_order_release);
        }

        auto Report(std::wstring UiText, std::string CallbackStatus = {})
            -> void
        {
            detail::UpdatePhoneWindowState(Window_, std::move(UiText), VideoW_, VideoH_, ScreenOff_, CanScreenOff_);
            if (!CallbackStatus.empty() && Options_.OnStatus)
            {
                Options_.OnStatus(std::move(CallbackStatus));
            }
        }

        auto RunNetwork()
            -> void
        {
            WSADATA Wsa{};
            (void)WSAStartup(MAKEWORD(2, 2), &Wsa);
            SOCKET Sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (Sock == INVALID_SOCKET)
            {
                Report(L"创建网络连接失败", "创建网络连接失败");
                Active_.store(false, std::memory_order_release);
                return;
            }
            const BOOL NoDelay = TRUE;
            setsockopt(Sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&NoDelay), sizeof(NoDelay));
            const DWORD HandshakeTimeoutMs = 35000;
            setsockopt(Sock, SOL_SOCKET, SO_RCVTIMEO,
                reinterpret_cast<const char*>(&HandshakeTimeoutMs), sizeof(HandshakeTimeoutMs));
            setsockopt(Sock, SOL_SOCKET, SO_SNDTIMEO,
                reinterpret_cast<const char*>(&HandshakeTimeoutMs), sizeof(HandshakeTimeoutMs));

            sockaddr_in Addr{};
            Addr.sin_family = AF_INET;
            Addr.sin_port = htons(Options_.Port);
            Addr.sin_addr.S_un.S_addr = htonl(Options_.Address.Value);

            Report(L"正在连接 " + Utf8ToWide(Options_.Address.Str()) + L"…");
            if (connect(Sock, reinterpret_cast<const sockaddr*>(&Addr), sizeof(Addr)) != 0)
            {
                closesocket(Sock);
                Report(L"无法连接手机，请确认手机已开启「允许电脑远控」且在同一局域网。", "连接手机失败");
                Active_.store(false, std::memory_order_release);
                return;
            }
            {
                std::scoped_lock Lock(WriteMtx_);
                Sock_ = Sock;
                ChannelReady_ = false;
                WriteSeq_ = 0;
            }

            try
            {
                // 1) Read Server HELLO: magic(4) + ver(1) + serverFp(32) + serverNonce(32) + serverPub(65)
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

                // 2) Generate ECDH + ClientNonce + Optional Same-Account HMAC Proof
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
                Auth.push_back(Options_.StartScreenOff ? 1u : 0u);
                Auth.push_back(static_cast<std::uint8_t>((CleanPc.size() >> 8) & 0xFFu));
                Auth.push_back(static_cast<std::uint8_t>(CleanPc.size() & 0xFFu));
                Auth.insert(Auth.end(), CleanPc.begin(), CleanPc.end());

                if (!SendAll(Sock, Auth.data(), Auth.size()))
                {
                    throw std::runtime_error("发送认证报文失败");
                }
                Report(HasAccount ? L"正在验证同账号身份…" : L"等待手机端核对 IP 并确认允许…");

                // 3) Read Auth Reply: status(1) + w(2) + h(2) + canScreenOff(1)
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
                    throw std::runtime_error("手机端真息屏引擎尚未激活，请先插 USB 点击「激活手机真息屏」");
                }
                if (Status != detail::StatusOk)
                {
                    throw std::runtime_error("手机端拒绝连接");
                }

                VideoW_ = (static_cast<unsigned>(Reply[1]) << 8) | Reply[2];
                VideoH_ = (static_cast<unsigned>(Reply[3]) << 8) | Reply[4];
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

                // Switch socket recv timeout to 1000ms so we can send 2s heartbeats cleanly
                const DWORD StreamTimeoutMs = 1000;
                setsockopt(Sock, SOL_SOCKET, SO_RCVTIMEO,
                    reinterpret_cast<const char*>(&StreamTimeoutMs), sizeof(StreamTimeoutMs));

                Report(L"已连接 · 等待首帧画面…");
                std::uint64_t ReadSeq = 0;
                auto NextPing = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                auto FpsWindowStart = std::chrono::steady_clock::now();
                unsigned FramesInWindow = 0;
                double LiveFps = 0.0;

                while (!Stopping_.load(std::memory_order_acquire))
                {
                    const auto Now = std::chrono::steady_clock::now();
                    if (Now >= NextPing)
                    {
                        NextPing = Now + std::chrono::seconds(2);
                        if (!SendEncrypted(detail::MsgPing, {}))
                        {
                            break;
                        }
                    }

                    std::uint8_t LenBe[4]{};
                    const int Got = recv(Sock, reinterpret_cast<char*>(LenBe), 4, MSG_WAITALL);
                    if (Got < 0)
                    {
                        const int Err = WSAGetLastError();
                        if (Err == WSAETIMEDOUT)
                        {
                            continue;
                        }
                        break;
                    }
                    if (Got != 4)
                    {
                        break;
                    }
                    const std::uint32_t FrameLen = (static_cast<std::uint32_t>(LenBe[0]) << 24) |
                        (static_cast<std::uint32_t>(LenBe[1]) << 16) |
                        (static_cast<std::uint32_t>(LenBe[2]) << 8) | LenBe[3];
                    if (FrameLen < 17 || FrameLen > 8u * 1024u * 1024u)
                    {
                        break;
                    }
                    std::vector<std::uint8_t> Cipher(FrameLen);
                    if (!RecvAll(Sock, Cipher.data(), Cipher.size()))
                    {
                        break;
                    }
                    const auto [Type, Body] = detail::DecryptGcmFrame(KeyS2C_, ReadSeq++, Cipher);
                    if (Type == detail::MsgVideoFrame && Body.size() > 14)
                    {
                        const std::uint8_t Flags = Body[0];
                        const bool IsHevc = (Flags & 4u) != 0;
                        const bool ScreenOffNow = (Flags & 8u) != 0;
                        const unsigned Fw = (static_cast<unsigned>(Body[1]) << 8) | Body[2];
                        const unsigned Fh = (static_cast<unsigned>(Body[3]) << 8) | Body[4];
                        std::uint64_t PtsUs = 0;
                        for (int i = 0; i < 8; ++i)
                        {
                            PtsUs = (PtsUs << 8) | Body[6 + i];
                        }
                        const bool StateChanged = Fw != VideoW_ || Fh != VideoH_ || ScreenOffNow != ScreenOff_;
                        VideoW_ = Fw;
                        VideoH_ = Fh;
                        ScreenOff_ = ScreenOffNow;
                        detail::PushPhoneDecoderFrame(Decoder_, detail::PhoneWindowRenderHwnd(Window_),
                            IsHevc, Fw, Fh, PtsUs,
                            std::span<const std::uint8_t>(Body.data() + 14, Body.size() - 14));
                        ++FramesInWindow;
                        const auto ElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - FpsWindowStart).count();
                        if (StateChanged || ElapsedMs >= 1000)
                        {
                            if (ElapsedMs >= 1000)
                            {
                                LiveFps = FramesInWindow * 1000.0 / static_cast<double>(ElapsedMs);
                                FramesInWindow = 0;
                                FpsWindowStart = std::chrono::steady_clock::now();
                            }
                            const std::wstring ModeTag = ScreenOff_ ? L"真息屏中" : L"亮屏中";
                            Report(ModeTag + L" · " + std::to_wstring(VideoW_) + L"×" +
                                std::to_wstring(VideoH_) + L" · " +
                                std::to_wstring(static_cast<int>(LiveFps + 0.5)) + L" fps");
                        }
                    }
                    else if (Type == detail::MsgPong && !Body.empty())
                    {
                        ScreenOff_ = Body[0] != 0;
                        Report((ScreenOff_ ? L"真息屏中 · " : L"亮屏中 · ") +
                            std::to_wstring(VideoW_) + L"×" + std::to_wstring(VideoH_));
                    }
                    else if (Type == detail::MsgError && !Body.empty())
                    {
                        const std::string ErrMsg(reinterpret_cast<const char*>(Body.data()), Body.size());
                        Report(L"手机端异常：" + Utf8ToWide(ErrMsg), ErrMsg);
                    }
                }
                if (!Stopping_.load(std::memory_order_acquire))
                {
                    Report(L"手机远控已断开（手机已自动恢复亮屏）");
                }
            }
            catch (const std::exception& Err)
            {
                if (!Stopping_.load(std::memory_order_acquire))
                {
                    Report(Utf8ToWide(Err.what()), Err.what());
                }
            }
            CloseSocket();
            detail::StopPhoneDecoder(Decoder_);
            Active_.store(false, std::memory_order_release);
        }

        PhoneConnectOptions Options_;
        std::shared_ptr<detail::PhoneVideoDecoder> Decoder_;
        std::shared_ptr<detail::PhoneWindow> Window_;
        std::thread NetThread_;
        std::atomic_bool Stopping_{false};
        std::atomic_bool Active_{false};

        std::mutex WriteMtx_;
        SOCKET Sock_ = INVALID_SOCKET;
        bool ChannelReady_ = false;
        detail::Key32 KeyC2S_{};
        detail::Key32 KeyS2C_{};
        std::uint64_t WriteSeq_ = 0;

        unsigned VideoW_ = 0;
        unsigned VideoH_ = 0;
        bool ScreenOff_ = false;
        bool CanScreenOff_ = false;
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
