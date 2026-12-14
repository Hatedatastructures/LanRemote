#include "MobileDirectState.hpp"
#include <LanRemote/Core/Fec.hpp>

#ifdef _WIN32
#include <mstcpip.h>
#endif

#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace lr::media
{
    namespace
    {
        [[nodiscard]] auto Base64Encode(std::span<const std::uint8_t> Data)
            -> std::string
        {
            std::string Out(((Data.size() + 2) / 3) * 4, '\0');
            const int Written = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(Out.data()),
                Data.data(), static_cast<int>(Data.size()));
            if (Written < 0)
            {
                throw std::runtime_error("base64 encode failed");
            }
            Out.resize(static_cast<std::size_t>(Written));
            return Out;
        }

#ifdef _WIN32
        [[nodiscard]] auto SendAll(SOCKET Sock, const std::uint8_t* Data, std::size_t Len)
            -> bool
        {
            std::size_t Sent = 0;
            while (Sent < Len)
            {
                const int Chunk = static_cast<int>(std::min<std::size_t>(Len - Sent, 512 * 1024));
                const int Rc = send(Sock, reinterpret_cast<const char*>(Data + Sent), Chunk, 0);
                if (Rc <= 0)
                {
                    return false;
                }
                Sent += static_cast<std::size_t>(Rc);
            }
            return true;
        }

        [[nodiscard]] auto RecvAll(SOCKET Sock, std::uint8_t* Data, std::size_t Len)
            -> bool
        {
            std::size_t Got = 0;
            while (Got < Len)
            {
                const int Chunk = static_cast<int>(std::min<std::size_t>(Len - Got, 256 * 1024));
                const int Rc = recv(Sock, reinterpret_cast<char*>(Data + Got), Chunk, 0);
                if (Rc <= 0)
                {
                    return false;
                }
                Got += static_cast<std::size_t>(Rc);
            }
            return true;
        }
#endif
    } // namespace

    auto MobileDirectHost::Impl::MarkFailed()
        -> void
    {
        if (!Failed_.exchange(true))
        {
            if (Options_.OnFailed)
            {
                Options_.OnFailed();
            }
        }
    }

    auto MobileDirectHost::Impl::GenerateSessionKey()
        -> void
    {
        if (RAND_bytes(Key_.data(), static_cast<int>(Key_.size())) != 1)
        {
            throw std::runtime_error("cannot generate direct stream key");
        }
        KeyB64_ = Base64Encode(Key_);
        std::memcpy(&SipKey0_, Key_.data(), 8);
        std::memcpy(&SipKey1_, Key_.data() + 8, 8);
    }

    auto MobileDirectHost::Impl::InitAesGcmKey(EVP_CIPHER_CTX* Ctx, bool Encrypt) const
        -> bool
    {
        if (Encrypt)
        {
            return EVP_EncryptInit_ex(Ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
                EVP_CIPHER_CTX_ctrl(Ctx, EVP_CTRL_GCM_SET_IVLEN,
                    static_cast<int>(detail::AeadNonceSize), nullptr) == 1 &&
                EVP_EncryptInit_ex(Ctx, nullptr, nullptr, Key_.data(), nullptr) == 1;
        }
        return EVP_DecryptInit_ex(Ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
            EVP_CIPHER_CTX_ctrl(Ctx, EVP_CTRL_GCM_SET_IVLEN,
                static_cast<int>(detail::AeadNonceSize), nullptr) == 1 &&
            EVP_DecryptInit_ex(Ctx, nullptr, nullptr, Key_.data(), nullptr) == 1;
    }

#ifdef _WIN32
    auto MobileDirectHost::Impl::OpenListenSocket()
        -> void
    {
        ListenSock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (ListenSock_ == INVALID_SOCKET)
        {
            throw std::runtime_error("cannot create direct stream listening socket");
        }
        BOOL Reuse = TRUE;
        setsockopt(ListenSock_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&Reuse),
            sizeof(Reuse));
        sockaddr_in Addr{};
        Addr.sin_family = AF_INET;
        Addr.sin_addr.s_addr = htonl(Options_.Local.Value);
        // 优先绑定防火墙放行的局域网直连媒体端口段 45900-45931，彻底消除 Windows 防火墙拦截随机端口导致的直连失败；
        // 仅当 32 个端口全部被占用时回退至系统分配端口。
        bool Bound = false;
        for (std::uint16_t Candidate = 45900u; Candidate <= 45931u; ++Candidate)
        {
            Addr.sin_port = htons(Candidate);
            if (bind(ListenSock_, reinterpret_cast<const sockaddr*>(&Addr), sizeof(Addr)) == 0)
            {
                Bound = true;
                break;
            }
        }
        if (!Bound)
        {
            Addr.sin_port = 0;
            Bound = bind(ListenSock_, reinterpret_cast<const sockaddr*>(&Addr), sizeof(Addr)) == 0;
        }
        if (!Bound || listen(ListenSock_, 1) != 0)
        {
            closesocket(ListenSock_);
            ListenSock_ = INVALID_SOCKET;
            throw std::runtime_error("cannot bind direct stream socket");
        }
        int AddrLen = sizeof(Addr);
        if (getsockname(ListenSock_, reinterpret_cast<sockaddr*>(&Addr), &AddrLen) != 0)
        {
            closesocket(ListenSock_);
            ListenSock_ = INVALID_SOCKET;
            throw std::runtime_error("cannot read direct stream port");
        }
        Port_ = ntohs(Addr.sin_port);
    }

    auto MobileDirectHost::Impl::AcceptAndAuthenticateClient()
        -> SOCKET
    {
        // 等待移动端连接（最长 10 秒，50ms 分片轮询确保 Close() 立即响应且不提前 closesocket）
        const auto AcceptDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        bool ReadyToAccept = false;
        while (!Stopping_.load() && std::chrono::steady_clock::now() < AcceptDeadline)
        {
            fd_set ReadSet{};
            FD_ZERO(&ReadSet);
            FD_SET(ListenSock_, &ReadSet);
            timeval Tv{0, 50000};
            const int Ready = select(0, &ReadSet, nullptr, nullptr, &Tv);
            if (Ready > 0)
            {
                ReadyToAccept = true;
                break;
            }
            if (Ready < 0)
            {
                break;
            }
        }
        if (!ReadyToAccept || Stopping_.load())
        {
            MarkFailed();
            return INVALID_SOCKET;
        }
        SOCKET Accepted = accept(ListenSock_, nullptr, nullptr);
        if (Accepted == INVALID_SOCKET || Stopping_.load())
        {
            if (Accepted != INVALID_SOCKET)
            {
                closesocket(Accepted);
            }
            MarkFailed();
            return INVALID_SOCKET;
        }
        {
            std::scoped_lock Lock(SockMutex_);
            if (Stopping_.load())
            {
                closesocket(Accepted);
                return INVALID_SOCKET;
            }
            ClientSock_ = Accepted;
        }

        BOOL NoDelay = TRUE;
        setsockopt(Accepted, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&NoDelay),
            sizeof(NoDelay));
        tcp_keepalive KeepAlive{};
        KeepAlive.onoff = 1;
        KeepAlive.keepalivetime = 3000;
        KeepAlive.keepaliveinterval = 1000;
        DWORD KeepAliveBytes = 0;
        WSAIoctl(Accepted, SIO_KEEPALIVE_VALS, &KeepAlive, sizeof(KeepAlive), nullptr, 0,
            &KeepAliveBytes, nullptr, nullptr);
        // 动态匹配目标码率的 TCP 发送缓冲（128KB~1MB），低码率保极限低队列、500Mbps 高码率不触发 TCP 窗口限速
        int SendBuf =
            detail::ComputeDirectSendBufferBytes(TargetBitrateKbps_.load(std::memory_order_relaxed));
        setsockopt(Accepted, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&SendBuf),
            sizeof(SendBuf));
        int RecvBuf = 64 * 1024;
        setsockopt(Accepted, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&RecvBuf),
            sizeof(RecvBuf));
        int Tos = 0xB8; // DSCP EF 最高优先级 Wi-Fi WMM 队列
        setsockopt(Accepted, IPPROTO_IP, IP_TOS, reinterpret_cast<const char*>(&Tos), sizeof(Tos));
        SharedWireBuf_.reserve(512 * 1024);
        DWORD SendTimeoutMs = 4000;
        setsockopt(Accepted, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&SendTimeoutMs),
            sizeof(SendTimeoutMs));
        DWORD AuthRecvTimeoutMs = 4000;
        setsockopt(Accepted, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&AuthRecvTimeoutMs),
            sizeof(AuthRecvTimeoutMs));

        // 校验移动端首包空明文 AEAD 握手，防止局域网未授权客户端连接此临时端口
        std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> AuthCtx(EVP_CIPHER_CTX_new(),
            EVP_CIPHER_CTX_free);
        SharedEncCtx_.reset(EVP_CIPHER_CTX_new());
        if (!AuthCtx || !SharedEncCtx_ || !InitAesGcmKey(AuthCtx.get(), false) ||
            !InitAesGcmKey(SharedEncCtx_.get(), true))
        {
            MarkFailed();
            return INVALID_SOCKET;
        }
        std::uint64_t RecvCounter = 0;
        std::vector<std::uint8_t> CipherBuf;
        std::vector<std::uint8_t> PlainBuf;
        if (!RecvAndDecrypt(Accepted, AuthCtx.get(), RecvCounter, CipherBuf, PlainBuf) ||
            !PlainBuf.empty())
        {
            MarkFailed();
            return INVALID_SOCKET;
        }
        DWORD NoRecvTimeout = 0;
        setsockopt(Accepted, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&NoRecvTimeout),
            sizeof(NoRecvTimeout));
        Connected_.store(true);
        {
            std::scoped_lock Lock(SockMutex_);
            if (Stopping_.load())
            {
                return INVALID_SOCKET;
            }
            InputThread_ =
                std::thread([this, Accepted, RecvCounter] { RunInputReader(Accepted, RecvCounter); });
            if (Options_.ShareAudio)
            {
                AudioThread_ = std::thread([this, Accepted] { RunAudioLoop(Accepted); });
            }
        }
        return Accepted;
    }

    // 零拷贝两段式流式 AES-256-GCM 加密发送（复用预扩展密钥表，消除整帧 memcpy 与密钥重扩展开销）。
    auto MobileDirectHost::Impl::SendPacket(SOCKET Sock, std::span<const std::uint8_t> Part1,
        std::span<const std::uint8_t> Part2, std::int64_t* OutSocketUs)
        -> bool
    {
        std::scoped_lock Lock(SendMutex_);
        if (Stopping_.load() || Failed_.load() || !SharedEncCtx_)
        {
            return false;
        }
        const auto TotalPlain = Part1.size() + Part2.size();
        const auto CipherLen = static_cast<std::uint32_t>(TotalPlain + detail::AeadTagSize);
        SharedWireBuf_.resize(4 + CipherLen);
        lr::detail::WriteBe32(SharedWireBuf_.data(), CipherLen);
        const auto Nonce =
            detail::BuildAeadNonce(detail::MobileHostToClientDir, SharedSendCounter_++);
        int OutLen1 = 0;
        int OutLen2 = 0;
        int FinalLen = 0;
        if (EVP_EncryptInit_ex(SharedEncCtx_.get(), nullptr, nullptr, nullptr, Nonce.data()) != 1)
        {
            return false;
        }
        if (!Part1.empty() &&
            EVP_EncryptUpdate(SharedEncCtx_.get(), SharedWireBuf_.data() + 4, &OutLen1, Part1.data(),
                static_cast<int>(Part1.size())) != 1)
        {
            return false;
        }
        if (!Part2.empty() &&
            EVP_EncryptUpdate(SharedEncCtx_.get(), SharedWireBuf_.data() + 4 + OutLen1, &OutLen2,
                Part2.data(), static_cast<int>(Part2.size())) != 1)
        {
            return false;
        }
        const int TotalOut = OutLen1 + OutLen2;
        if (EVP_EncryptFinal_ex(SharedEncCtx_.get(), SharedWireBuf_.data() + 4 + TotalOut,
                &FinalLen) != 1 ||
            EVP_CIPHER_CTX_ctrl(SharedEncCtx_.get(), EVP_CTRL_GCM_GET_TAG,
                static_cast<int>(detail::AeadTagSize),
                SharedWireBuf_.data() + 4 + TotalOut + FinalLen) != 1)
        {
            return false;
        }
        const auto SockStart = OutSocketUs ? std::chrono::steady_clock::now()
                                           : std::chrono::steady_clock::time_point{};
        if (!SendAll(Sock, SharedWireBuf_.data(), SharedWireBuf_.size()))
        {
            return false;
        }
        if (OutSocketUs)
        {
            *OutSocketUs = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - SockStart)
                               .count();
        }
        BytesSent_.fetch_add(SharedWireBuf_.size(), std::memory_order_relaxed);
        return true;
    }

    auto MobileDirectHost::Impl::RecvAndDecrypt(SOCKET Sock, EVP_CIPHER_CTX* Ctx,
        std::uint64_t& Counter, std::vector<std::uint8_t>& CipherBuf,
        std::vector<std::uint8_t>& PlainBuf)
        -> bool
    {
        std::uint8_t LenBuf[4]{};
        if (!RecvAll(Sock, LenBuf, 4))
        {
            return false;
        }
        const auto TotalLen = lr::detail::ReadBe32(LenBuf);
        if (TotalLen < detail::AeadTagSize || TotalLen > detail::MobileMaxFrameBytes)
        {
            return false;
        }
        CipherBuf.resize(TotalLen);
        if (!RecvAll(Sock, CipherBuf.data(), TotalLen))
        {
            return false;
        }
        const auto PlainLen = TotalLen - detail::AeadTagSize;
        PlainBuf.resize(PlainLen);
        const auto Nonce = detail::BuildAeadNonce(detail::MobileClientToHostDir, Counter++);
        int OutLen = 0;
        int FinalLen = 0;
        if (EVP_DecryptInit_ex(Ctx, nullptr, nullptr, nullptr, Nonce.data()) != 1)
        {
            return false;
        }
        if (PlainLen > 0 &&
            EVP_DecryptUpdate(Ctx, PlainBuf.data(), &OutLen, CipherBuf.data(),
                static_cast<int>(PlainLen)) != 1)
        {
            return false;
        }
        if (EVP_CIPHER_CTX_ctrl(Ctx, EVP_CTRL_GCM_SET_TAG, static_cast<int>(detail::AeadTagSize),
                CipherBuf.data() + PlainLen) != 1)
        {
            return false;
        }
        if (EVP_DecryptFinal_ex(Ctx, PlainBuf.data() + OutLen, &FinalLen) != 1)
        {
            return false;
        }
        PlainBuf.resize(static_cast<std::size_t>(OutLen + FinalLen));
        return true;
    }

    auto MobileDirectHost::Impl::SendDisplayChangedNotice(SOCKET Sock, unsigned Width, unsigned Height,
        unsigned DisplayId)
        -> bool
    {
        std::array<std::uint8_t, 13> Notice{};
        Notice[0] = detail::MsgDisplayChanged;
        lr::detail::WriteBe32(Notice.data() + 1, Width);
        lr::detail::WriteBe32(Notice.data() + 5, Height);
        lr::detail::WriteBe32(Notice.data() + 9, DisplayId);
        return SendPacket(Sock, Notice);
    }

    auto MobileDirectHost::Impl::SendVideoFramePayload(SOCKET Sock,
        std::span<const std::uint8_t> Payload, bool IsKey, std::uint64_t NowUs,
        std::int64_t& OutSendUs, bool& OutUsedTcp)
        -> bool
    {
        std::array<std::uint8_t, 10> VideoHeader{};
        VideoHeader[0] = detail::MsgVideoAu;
        lr::detail::WriteBe64(VideoHeader.data() + 1, NowUs);
        VideoHeader[9] = IsKey ? 1u : 0u;
        OutSendUs = 0;
        OutUsedTcp = false;
        constexpr std::size_t MaxUdpCipherFrameBytes =
            detail::MaxUdpFrameSlices * detail::UdpMaxSliceBytes;
        const std::size_t CipherLen =
            detail::AeadNonceSize + VideoHeader.size() + Payload.size() + detail::AeadTagSize;
        if (UdpClientActive_.load(std::memory_order_acquire))
        {
            if (UdpNeedFirstKey_.load(std::memory_order_acquire))
            {
                if (!IsKey)
                {
                    return true;
                }
                UdpNeedFirstKey_.store(false, std::memory_order_release);
            }
            if (CipherLen <= MaxUdpCipherFrameBytes)
            {
                const std::uint32_t FrameId = ++UdpFrameSeq_;
                const std::uint32_t TsUs32 = static_cast<std::uint32_t>(NowUs & 0xFFFFFFFFull);
                if (DispatchUdpVideoFrame(FrameId, VideoHeader, Payload, IsKey, TsUs32))
                {
                    return true;
                }
            }
        }
        OutUsedTcp = true;
        return SendPacket(Sock, VideoHeader, Payload, &OutSendUs);
    }

    auto MobileDirectHost::Impl::UpdateTcpAimd(bool UsedTcp, bool IsKey, std::int64_t SendUs,
        std::chrono::steady_clock::time_point SendEnd, TcpAimdState& Aimd)
        -> void
    {
        // 3ms 级零缓冲膨胀 AIMD：仅在纯 TCP 视频路径且未锁定满码率时生效
        if (!UsedTcp || UdpClientActive_.load(std::memory_order_acquire) ||
            FullBitrate_.load(std::memory_order_acquire))
        {
            return;
        }
        if (!IsKey && SendUs > 2500)
        {
            Aimd.CleanSince = SendEnd;
            if (SendEnd - Aimd.LastCongestionCut >= std::chrono::milliseconds(180))
            {
                const unsigned Cur = CurrentBitrateKbps_.load(std::memory_order_relaxed);
                const unsigned Floor =
                    std::min(6000u, TargetBitrateKbps_.load(std::memory_order_relaxed));
                const unsigned Next = std::max(Floor, (Cur * 17u) / 20u);
                if (Next < Cur)
                {
                    ApplyEncoderBitrate(Next, false);
                    Aimd.LastCongestionCut = SendEnd;
                }
            }
        }
        else if (SendUs < 1200 && SendEnd - Aimd.CleanSince >= std::chrono::milliseconds(600))
        {
            const unsigned Cur = CurrentBitrateKbps_.load(std::memory_order_relaxed);
            const unsigned Target = TargetBitrateKbps_.load(std::memory_order_relaxed);
            if (Cur < Target)
            {
                const unsigned Next = std::min(Target, Cur + std::max(1000u, Cur / 10u));
                ApplyEncoderBitrate(Next, false);
            }
            Aimd.CleanSince = SendEnd;
        }
    }

    auto MobileDirectHost::Impl::UpdateTcpSendBuffer(unsigned Kbps)
        -> void
    {
        std::scoped_lock SockLock(SockMutex_);
        if (ClientSock_ != INVALID_SOCKET)
        {
            int SendBuf = detail::ComputeDirectSendBufferBytes(Kbps);
            setsockopt(ClientSock_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&SendBuf),
                sizeof(SendBuf));
        }
    }

    auto MobileDirectHost::Impl::ShutdownClientSocket()
        -> void
    {
        std::scoped_lock Lock(SockMutex_);
        if (ClientSock_ != INVALID_SOCKET)
        {
            shutdown(ClientSock_, SD_BOTH);
        }
    }

    auto MobileDirectHost::Impl::CloseTcpSockets()
        -> void
    {
        std::scoped_lock Lock(SockMutex_);
        if (ClientSock_ != INVALID_SOCKET)
        {
            closesocket(ClientSock_);
            ClientSock_ = INVALID_SOCKET;
        }
        if (ListenSock_ != INVALID_SOCKET)
        {
            closesocket(ListenSock_);
            ListenSock_ = INVALID_SOCKET;
        }
    }

    auto MobileDirectHost::Impl::RunInputReader(SOCKET Sock, std::uint64_t NextRecvSeq)
        -> void
    {
        const detail::ScopedMmcssPriority ThreadGuard(
            L"Games", nullptr, false, THREAD_PRIORITY_HIGHEST);
        std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> DecCtx(EVP_CIPHER_CTX_new(),
            EVP_CIPHER_CTX_free);
        if (!DecCtx || !InitAesGcmKey(DecCtx.get(), false))
        {
            MarkFailed();
            return;
        }
        std::vector<std::uint8_t> CipherBuf;
        std::vector<std::uint8_t> PlainBuf;
        std::uint64_t Counter = NextRecvSeq;
        while (!Stopping_.load() && !Failed_.load())
        {
            if (!RecvAndDecrypt(Sock, DecCtx.get(), Counter, CipherBuf, PlainBuf))
            {
                MarkFailed();
                break;
            }
            if (PlainBuf.empty())
            {
                continue;
            }
            const auto MsgType = PlainBuf[0];
            if (MsgType == detail::MsgInput && PlainBuf.size() == 1 + InputPacket{}.size())
            {
                if (const auto Event = DecodeInput(std::span(PlainBuf.data() + 1, InputPacket{}.size())))
                {
                    if (Options_.OnInput)
                    {
                        Options_.OnInput(*Event);
                    }
                }
            }
            else if (MsgType == detail::MsgRequestKeyframe)
            {
                ForceKeyframe();
            }
            else if (MsgType == detail::MsgPing && PlainBuf.size() == 9)
            {
                // 立即原样回传 8 字节客户端单调时间戳，实现亚毫秒级网络 RTT 实测
                if (!SendPacket(Sock, PlainBuf))
                {
                    MarkFailed();
                    break;
                }
            }
            else if (MsgType == detail::MsgAudioToggle && PlainBuf.size() >= 2)
            {
                AudioEnabled_.store(PlainBuf[1] != 0, std::memory_order_relaxed);
            }
            else if (MsgType == detail::MsgSetBitrate && PlainBuf.size() == 5)
            {
                const auto RequestedKbps = lr::detail::ReadBe32(PlainBuf.data() + 1);
                SetBitrateKbps(RequestedKbps);
            }
            else if (MsgType == detail::MsgStreamPerf && PlainBuf.size() >= 2)
            {
                const bool FullFps = (PlainBuf[1] & 1u) != 0;
                const bool FullBitrate = (PlainBuf[1] & 2u) != 0;
                SetStreamPerformance(FullFps, FullBitrate);
            }
            else if (MsgType == detail::MsgVoiceUplink && PlainBuf.size() > 1)
            {
                if (Options_.OnVoiceFrame)
                {
                    Options_.OnVoiceFrame(
                        std::span<const std::uint8_t>(PlainBuf.data() + 1, PlainBuf.size() - 1));
                }
            }
        }
    }
#endif
} // namespace lr::media
