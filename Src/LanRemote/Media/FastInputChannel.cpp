#include <LanRemote/Media/FastInputChannel.hpp>
#include <LanRemote/Core/DirectTransport.hpp>
#include <LanRemote/Signaling/P2pPunch.hpp>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <openssl/rand.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>

namespace lr::media
{
    namespace
    {
        namespace asio = boost::asio;
        using asio::ip::udp;

        // 32 字节极速输入帧：
        // [0..1] Magic "FI"
        // [2]    Kind: 1=InputEvent, 2=EchoPing, 3=EchoPong
        // [3]    Version (1)
        // [4..7] Seq (u32 BE)
        // [8..11] TimestampUs (u32 BE)
        // [12..13] DisplayId (u16 BE)
        // [14..23] InputPacket (10B) 或 Ping 载荷
        // [24..31] SipHash-1-3 MAC (8B over bytes [0..23])
        constexpr std::size_t FastPacketSize = 32;
        constexpr std::uint8_t FastMagic0 = 'F';
        constexpr std::uint8_t FastMagic1 = 'I';
        constexpr std::uint8_t FastKindInput = 1;
        constexpr std::uint8_t FastKindPing = 2;
        constexpr std::uint8_t FastKindPong = 3;
        constexpr std::uint8_t FastVersion = 1;

        void WriteBe16(std::uint8_t* P, std::uint16_t V) noexcept
        {
            P[0] = static_cast<std::uint8_t>(V >> 8);
            P[1] = static_cast<std::uint8_t>(V & 0xFFu);
        }

        void WriteBe32(std::uint8_t* P, std::uint32_t V) noexcept
        {
            P[0] = static_cast<std::uint8_t>(V >> 24);
            P[1] = static_cast<std::uint8_t>((V >> 16) & 0xFFu);
            P[2] = static_cast<std::uint8_t>((V >> 8) & 0xFFu);
            P[3] = static_cast<std::uint8_t>(V & 0xFFu);
        }

        void WriteBe64(std::uint8_t* P, std::uint64_t V) noexcept
        {
            for (std::size_t I = 0; I < 8; ++I)
                P[I] = static_cast<std::uint8_t>((V >> (56 - I * 8)) & 0xFFu);
        }

        auto ReadBe16(const std::uint8_t* P) noexcept -> std::uint16_t
        {
            return static_cast<std::uint16_t>((std::uint16_t{P[0]} << 8) | P[1]);
        }

        auto ReadBe32(const std::uint8_t* P) noexcept -> std::uint32_t
        {
            return (std::uint32_t{P[0]} << 24) | (std::uint32_t{P[1]} << 16) |
                (std::uint32_t{P[2]} << 8) | P[3];
        }

        auto ReadBe64(const std::uint8_t* P) noexcept -> std::uint64_t
        {
            std::uint64_t V = 0;
            for (std::size_t I = 0; I < 8; ++I)
                V = (V << 8) | P[I];
            return V;
        }

        void ApplyLowLatencyUdpOptions(udp::socket& Socket) noexcept
        {
            boost::system::error_code Ec;
            Socket.non_blocking(true, Ec);
            Socket.set_option(asio::socket_base::send_buffer_size(256 * 1024), Ec);
            Socket.set_option(asio::socket_base::receive_buffer_size(256 * 1024), Ec);
            const auto Native = Socket.native_handle();
            const int Tos = 0xB8; // DSCP EF (46) 最高优先级无线/交换机队列
            (void)::setsockopt(Native, IPPROTO_IP, IP_TOS, reinterpret_cast<const char*>(&Tos), sizeof(Tos));
#ifdef _WIN32
            // 禁用 Windows UDP ICMP Port Unreachable -> WSAECONNRESET，避免多候选探活期间读循环报错抖动
            BOOL ConnReset = FALSE;
            DWORD BytesReturned = 0;
            constexpr DWORD SioUdpConnReset = 0x9800000Cu;
            (void)::WSAIoctl(Native, SioUdpConnReset, &ConnReset, sizeof(ConnReset),
                nullptr, 0, &BytesReturned, nullptr, nullptr);
#endif
        }

        auto PackEndpoint(const udp::endpoint& Ep) noexcept -> std::uint64_t
        {
            const auto IpHost = Ep.address().is_v4() ? Ep.address().to_v4().to_uint() : 0u;
            const auto PortHost = Ep.port();
            return (std::uint64_t{IpHost} << 16) | std::uint64_t{PortHost};
        }

        auto NowLow32Us(std::chrono::steady_clock::time_point Origin) noexcept -> std::uint32_t
        {
            return static_cast<std::uint32_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - Origin).count());
        }

        auto BuildFastPacket(std::uint8_t Kind, std::uint32_t Seq, std::uint32_t TimestampUs,
            std::uint16_t DisplayId, std::span<const std::uint8_t> Payload,
            std::uint64_t Key0, std::uint64_t Key1) noexcept -> std::array<std::uint8_t, FastPacketSize>
        {
            std::array<std::uint8_t, FastPacketSize> Buf{};
            Buf[0] = FastMagic0;
            Buf[1] = FastMagic1;
            Buf[2] = Kind;
            Buf[3] = FastVersion;
            WriteBe32(Buf.data() + 4, Seq);
            WriteBe32(Buf.data() + 8, TimestampUs);
            WriteBe16(Buf.data() + 12, DisplayId);
            const std::size_t CopyLen = std::min<std::size_t>(Payload.size(), 10u);
            std::copy_n(Payload.begin(), CopyLen, Buf.begin() + 14);
            const std::uint64_t Mac = SipHash13(Key0, Key1, std::span<const std::uint8_t>(Buf.data(), 24));
            WriteBe64(Buf.data() + 24, Mac);
            return Buf;
        }

        auto VerifyFastPacket(std::span<const std::uint8_t> Data, std::uint64_t Key0,
            std::uint64_t Key1) noexcept -> bool
        {
            if (Data.size() != FastPacketSize || Data[0] != FastMagic0 || Data[1] != FastMagic1 ||
                Data[3] != FastVersion)
            {
                return false;
            }
            const std::uint64_t Expected = SipHash13(Key0, Key1, Data.subspan(0, 24));
            return Expected == ReadBe64(Data.data() + 24);
        }

    } // namespace

    struct FastInputReceiver::Impl : std::enable_shared_from_this<Impl>
    {
        Impl(asio::io_context& /*ExternalIo*/, IPv4 BindIp, InputCallback Callback)
            : WorkGuard_(asio::make_work_guard(PrivateIo_)),
              Strand_(asio::make_strand(PrivateIo_)),
              Socket_(Strand_),
              OnInput_(std::move(Callback))
        {
            std::array<std::uint8_t, 16> KeyBytes{};
            if (RAND_bytes(KeyBytes.data(), static_cast<int>(KeyBytes.size())) != 1)
                throw std::runtime_error("fast input key generation failed");
            std::memcpy(&Offer_.Key0, KeyBytes.data(), 8);
            std::memcpy(&Offer_.Key1, KeyBytes.data() + 8, 8);

            boost::system::error_code Ec;
            Socket_.open(udp::v4(), Ec);
            if (Ec)
                throw std::runtime_error("fast input socket open failed");
            // 若指定 BindIp 则绑定到具体网卡或 0.0.0.0（保证 LAN 与 STUN 反射路径均可达）
            const auto Addr = BindIp.Value == 0
                ? asio::ip::address_v4::any()
                : asio::ip::address_v4(BindIp.Value);
            Socket_.bind(udp::endpoint(Addr, 0), Ec);
            if (Ec)
            {
                Socket_.bind(udp::endpoint(asio::ip::address_v4::any(), 0), Ec);
                if (Ec)
                    throw std::runtime_error("fast input socket bind failed");
            }
            ApplyLowLatencyUdpOptions(Socket_);
            Offer_.LocalPort = Socket_.local_endpoint().port();
        }

        ~Impl()
        {
            Close();
        }

        void Start(bool DiscoverStun)
        {
            auto Self = shared_from_this();
            asio::co_spawn(Strand_,
                [Self, DiscoverStun]() -> asio::awaitable<void>
                {
                    if (DiscoverStun)
                    {
                        if (auto Mapped = co_await DiscoverPublicEndpoint(Self->Socket_, {},
                                std::chrono::milliseconds(450)))
                        {
                            std::scoped_lock Guard(Self->MetaMutex_);
                            Self->Offer_.PublicIp = Mapped->PublicIp;
                            Self->Offer_.PublicPort = Mapped->PublicPort;
                        }
                    }
                    co_await Self->RecvLoop();
                },
                asio::detached);
            // 独立高优先级实时 I/O 线程：彻底隔离 TLS/剪贴板/磁盘日志/GStreamer 锁，保证鼠标 UDP 包亚毫秒唤醒注入。
            Worker_ = std::thread(
                [this]()
                {
#ifdef _WIN32
                    HANDLE Mmcss = nullptr;
                    using SetMmFn = HANDLE(WINAPI*)(LPCWSTR, LPDWORD);
                    using RevertMmFn = BOOL(WINAPI*)(HANDLE);
                    const HMODULE Avrt = LoadLibraryW(L"avrt.dll");
                    if (Avrt)
                    {
                        if (const auto SetMm = reinterpret_cast<SetMmFn>(
                                GetProcAddress(Avrt, "AvSetMmThreadCharacteristicsW")))
                        {
                            DWORD Index = 0;
                            Mmcss = SetMm(L"Games", &Index);
                        }
                    }
                    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#endif
                    PrivateIo_.run();
#ifdef _WIN32
                    if (Mmcss && Avrt)
                    {
                        if (const auto RevertMm = reinterpret_cast<RevertMmFn>(
                                GetProcAddress(Avrt, "AvRevertMmThreadCharacteristics")))
                        {
                            RevertMm(Mmcss);
                        }
                    }
                    if (Avrt)
                        FreeLibrary(Avrt);
#endif
                });
        }

        auto RecvLoop() -> asio::awaitable<void>
        {
            std::array<std::uint8_t, 128> Buf{};
            udp::endpoint Sender;
            std::uint32_t HighestSeq = 0;
            std::uint32_t HighestMoveSeq = 0;
            std::uint64_t ReplayMask = 0;

            auto ProcessOne = [&](std::size_t Bytes, const udp::endpoint& From)
            {
                if (!VerifyFastPacket(std::span<const std::uint8_t>(Buf.data(), Bytes),
                        Offer_.Key0, Offer_.Key1))
                {
                    return;
                }
                const std::uint8_t Kind = Buf[2];
                const std::uint32_t Seq = ReadBe32(Buf.data() + 4);
                const std::uint32_t TsUs = ReadBe32(Buf.data() + 8);
                const std::uint16_t DisplayId = ReadBe16(Buf.data() + 12);

                if (Kind == FastKindPing)
                {
                    std::array<std::uint8_t, 10> Echo{};
                    std::copy_n(Buf.data() + 14, 10, Echo.begin());
                    const auto Pong = BuildFastPacket(FastKindPong, Seq, TsUs, DisplayId, Echo,
                        Offer_.Key0, Offer_.Key1);
                    boost::system::error_code SendEc;
                    Socket_.send_to(asio::buffer(Pong), From, 0, SendEc);
                    return;
                }
                if (Kind != FastKindInput)
                    return;

                // 64 位滑动防重放窗口（拒绝重放攻击）
                if (Seq > 0)
                {
                    if (Seq > HighestSeq)
                    {
                        const std::uint32_t Shift = Seq - HighestSeq;
                        ReplayMask = Shift >= 64 ? 1ull : ((ReplayMask << Shift) | 1ull);
                        HighestSeq = Seq;
                    }
                    else
                    {
                        const std::uint32_t Diff = HighestSeq - Seq;
                        if (Diff >= 64 || ((ReplayMask >> Diff) & 1ull) != 0)
                            return;
                        ReplayMask |= (1ull << Diff);
                    }
                }

                if (const auto Event = DecodeInput(std::span<const std::uint8_t>(Buf.data() + 14, InputPacket{}.size())))
                {
                    // 绝对鼠标移动强制严格单调递增：丢弃 Wi-Fi 乱序迟到的旧移动包，杜绝光标倒退回弹！
                    if (Event->Kind == InputKind::Move && Seq > 0)
                    {
                        if (Seq <= HighestMoveSeq)
                            return;
                        HighestMoveSeq = Seq;
                    }
                    PacketsAccepted_.fetch_add(1, std::memory_order_relaxed);
                    if (OnInput_)
                        OnInput_(*Event, DisplayId);
                }
            };

            while (!Stopped_.load(std::memory_order_acquire))
            {
                auto [Ec, Bytes] = co_await Socket_.async_receive_from(asio::buffer(Buf), Sender,
                    asio::as_tuple(asio::use_awaitable));
                if (Ec)
                {
                    if (Stopped_.load(std::memory_order_acquire) || Ec == asio::error::operation_aborted)
                        break;
                    continue;
                }
                ProcessOne(Bytes, Sender);
                // 每次唤醒后非阻塞批量排空内核 UDP 队列（最多 64 包），大幅降低 1000Hz 拖动时的 IOCP 唤醒抖动
                for (int Batch = 0; Batch < 64 && !Stopped_.load(std::memory_order_acquire); ++Batch)
                {
                    boost::system::error_code PollEc;
                    udp::endpoint ExtraSender;
                    const std::size_t ExtraBytes = Socket_.receive_from(asio::buffer(Buf), ExtraSender, 0, PollEc);
                    if (PollEc || ExtraBytes == 0)
                        break;
                    ProcessOne(ExtraBytes, ExtraSender);
                }
            }
        }

        void PunchToClient(std::vector<Address> Candidates)
        {
            auto Self = shared_from_this();
            asio::post(Strand_,
                [Self, Candidates = std::move(Candidates)]()
                {
                    if (Self->Stopped_.load(std::memory_order_acquire) || !Self->Socket_.is_open())
                        return;
                    std::array<std::uint8_t, 10> Zero{};
                    const auto Pong = BuildFastPacket(FastKindPong, 0, 0, 0, Zero,
                        Self->Offer_.Key0, Self->Offer_.Key1);
                    boost::system::error_code Ec;
                    for (const auto& Addr : Candidates)
                    {
                        if (Addr.Port == 0 || Addr.Ip.Value == 0)
                            continue;
                        Self->Socket_.send_to(asio::buffer(Pong),
                            udp::endpoint(asio::ip::address_v4(Addr.Ip.Value), Addr.Port), 0, Ec);
                    }
                });
        }

        void Close()
        {
            if (!Stopped_.exchange(true, std::memory_order_acq_rel))
            {
                asio::post(Strand_,
                    [this]()
                    {
                        boost::system::error_code Ec;
                        Socket_.close(Ec);
                        WorkGuard_.reset();
                    });
            }
            std::thread ToJoin;
            {
                std::scoped_lock Guard(WorkerMutex_);
                if (Worker_.joinable() && Worker_.get_id() != std::this_thread::get_id())
                    ToJoin = std::move(Worker_);
            }
            if (ToJoin.joinable())
                ToJoin.join();
        }

        asio::io_context PrivateIo_;
        asio::executor_work_guard<asio::io_context::executor_type> WorkGuard_;
        asio::strand<asio::io_context::executor_type> Strand_;
        udp::socket Socket_;
        InputCallback OnInput_;
        std::mutex WorkerMutex_;
        std::thread Worker_;
        mutable std::mutex MetaMutex_;
        FastInputOfferInfo Offer_{};
        std::atomic_bool Stopped_{false};
        std::atomic<std::uint64_t> PacketsAccepted_{0};
    };

    FastInputReceiver::FastInputReceiver(asio::io_context& Io, IPv4 BindIp, InputCallback OnInput,
        bool DiscoverStun)
        : State_(std::make_shared<Impl>(Io, BindIp, std::move(OnInput)))
    {
        State_->Start(DiscoverStun);
    }

    FastInputReceiver::~FastInputReceiver()
    {
        Close();
    }

    auto FastInputReceiver::OfferInfo() const noexcept -> FastInputOfferInfo
    {
        std::scoped_lock Guard(State_->MetaMutex_);
        return State_->Offer_;
    }

    void FastInputReceiver::PunchToClient(std::vector<Address> ClientCandidates)
    {
        if (State_)
            State_->PunchToClient(std::move(ClientCandidates));
    }

    auto FastInputReceiver::PacketsAccepted() const noexcept -> std::uint64_t
    {
        return State_ ? State_->PacketsAccepted_.load(std::memory_order_relaxed) : 0;
    }

    void FastInputReceiver::Close()
    {
        if (State_)
            State_->Close();
    }

    struct FastInputSender::Impl : std::enable_shared_from_this<Impl>
    {
        Impl(asio::io_context& /*ExternalIo*/, const FastInputOfferInfo& Offer,
            std::vector<Address> HostCandidates)
            : WorkGuard_(asio::make_work_guard(PrivateIo_)),
              Strand_(asio::make_strand(PrivateIo_)),
              Socket_(Strand_),
              ProbeTimer_(Strand_),
              Key0_(Offer.Key0), Key1_(Offer.Key1), Origin_(std::chrono::steady_clock::now())
        {
            boost::system::error_code Ec;
            Socket_.open(udp::v4(), Ec);
            if (Ec)
                throw std::runtime_error("fast input sender socket open failed");
            Socket_.bind(udp::endpoint(asio::ip::address_v4::any(), 0), Ec);
            if (Ec)
                throw std::runtime_error("fast input sender socket bind failed");
            ApplyLowLatencyUdpOptions(Socket_);
            LocalPort_ = Socket_.local_endpoint().port();
            NativeSock_.store(static_cast<std::uintptr_t>(Socket_.native_handle()), std::memory_order_release);

            for (const auto& Candidate : HostCandidates)
            {
                if (Candidate.Port != 0 && Candidate.Ip.Value != 0)
                    Candidates_.emplace_back(asio::ip::address_v4(Candidate.Ip.Value), Candidate.Port);
            }
            if (Offer.PublicPort != 0 && Offer.PublicIp.Value != 0)
            {
                Candidates_.emplace_back(asio::ip::address_v4(Offer.PublicIp.Value), Offer.PublicPort);
            }
            if (!Candidates_.empty())
            {
                ActivePeer_ = Candidates_.front();
                ActivePeerPacked_.store(PackEndpoint(ActivePeer_), std::memory_order_release);
            }
        }

        ~Impl()
        {
            Close();
        }

        void Start()
        {
            auto Self = shared_from_this();
            asio::co_spawn(Strand_, [Self]() -> asio::awaitable<void> { co_await Self->RecvLoop(); },
                asio::detached);
            asio::co_spawn(Strand_, [Self]() -> asio::awaitable<void> { co_await Self->ProbeLoop(); },
                asio::detached);
            // 独立高优先级探活/回包线程：避免 FastInputSender 测速与故障切换被公共 IoContext 任务抢占。
            Worker_ = std::thread(
                [this]()
                {
#ifdef _WIN32
                    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#endif
                    PrivateIo_.run();
                });
        }

        auto ProbeLoop() -> asio::awaitable<void>
        {
            unsigned FastProbes = 0;
            while (!Stopped_.load(std::memory_order_acquire))
            {
                // 保活探活：若连续 750ms（约 3~4 次探活）未收到 Pong，立即撤销 Ready_ 无缝回退 SCTP，杜绝 2.5s 输入黑洞
                if (Ready_.load(std::memory_order_acquire))
                {
                    const auto LastMs = LastPongMs_.load(std::memory_order_acquire);
                    const auto NowMs = static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - Origin_)
                            .count());
                    if (LastMs > 0 && NowMs > LastMs + 750u)
                    {
                        Ready_.store(false, std::memory_order_release);
                        FastProbes = 0;
                    }
                }
                std::array<std::uint8_t, 10> Zero{};
                const std::uint32_t NowUs = NowLow32Us(Origin_);
                const std::uint32_t Seq = PingSeq_.fetch_add(1, std::memory_order_relaxed) + 1;
                const auto Ping = BuildFastPacket(FastKindPing, Seq, NowUs, 0, Zero, Key0_, Key1_);

                if (Ready_.load(std::memory_order_acquire))
                {
                    if (!Socket_.is_open())
                        break;
                    boost::system::error_code SendEc;
                    Socket_.send_to(asio::buffer(Ping), ActivePeer_, 0, SendEc);
                    ProbeTimer_.expires_after(std::chrono::milliseconds(200));
                }
                else
                {
                    if (!Socket_.is_open())
                        break;
                    boost::system::error_code SendEc;
                    for (const auto& Target : Candidates_)
                    {
                        Socket_.send_to(asio::buffer(Ping), Target, 0, SendEc);
                    }
                    ++FastProbes;
                    ProbeTimer_.expires_after(FastProbes < 25 ? std::chrono::milliseconds(40)
                                                              : std::chrono::milliseconds(250));
                }
                auto [Ec] = co_await ProbeTimer_.async_wait(asio::as_tuple(asio::use_awaitable));
                if (Ec)
                    break;
            }
        }

        auto RecvLoop() -> asio::awaitable<void>
        {
            std::array<std::uint8_t, 128> Buf{};
            udp::endpoint Sender;
            while (!Stopped_.load(std::memory_order_acquire))
            {
                auto [Ec, Bytes] = co_await Socket_.async_receive_from(asio::buffer(Buf), Sender,
                    asio::as_tuple(asio::use_awaitable));
                if (Ec)
                {
                    if (Stopped_.load(std::memory_order_acquire) || Ec == asio::error::operation_aborted)
                        break;
                    continue;
                }
                if (!VerifyFastPacket(std::span<const std::uint8_t>(Buf.data(), Bytes), Key0_, Key1_))
                    continue;
                if (Buf[2] != FastKindPong)
                    continue;
                const std::uint32_t SentUs = ReadBe32(Buf.data() + 8);
                if (SentUs != 0)
                {
                    const std::uint32_t NowUs = NowLow32Us(Origin_);
                    const std::uint32_t DiffUs = NowUs - SentUs;
                    if (DiffUs < 5'000'000u)
                    {
                        const double SampleMs = static_cast<double>(DiffUs) / 1000.0;
                        InputRttUs_.store(DiffUs, std::memory_order_relaxed);
                        (void)SampleMs;
                    }
                }
                ActivePeer_ = Sender;
                ActivePeerPacked_.store(PackEndpoint(Sender), std::memory_order_release);
                LastPongMs_.store(
                    static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - Origin_)
                            .count()),
                    std::memory_order_release);
                Ready_.store(true, std::memory_order_release);
            }
        }

        auto TrySend(const Input& Event, std::uint16_t DisplayId) noexcept -> bool
        {
            if (Stopped_.load(std::memory_order_acquire) || !Ready_.load(std::memory_order_acquire))
                return false;
            const auto Packed = ActivePeerPacked_.load(std::memory_order_acquire);
            const auto RawSock = NativeSock_.load(std::memory_order_acquire);
            if (!Packed || !RawSock)
                return false;
            const auto Encoded = EncodeInput(Event);
            const std::uint32_t Seq = InputSeq_.fetch_add(1, std::memory_order_relaxed) + 1;
            const std::uint32_t TsUs = NowLow32Us(Origin_);
            const auto Packet = BuildFastPacket(FastKindInput, Seq, TsUs, DisplayId, Encoded, Key0_, Key1_);

            // 完全无锁非阻塞原语直发：彻底消除 Win32 UI 线程上的 SocketMutex_ 竞争与 Boost.Asio 跨线程操作 UB
            sockaddr_in Dest{};
            Dest.sin_family = AF_INET;
            Dest.sin_addr.s_addr = htonl(static_cast<std::uint32_t>(Packed >> 16));
            Dest.sin_port = htons(static_cast<std::uint16_t>(Packed & 0xFFFFu));
            const auto Sent = ::sendto(static_cast<udp::socket::native_handle_type>(RawSock),
                reinterpret_cast<const char*>(Packet.data()), static_cast<int>(Packet.size()), 0,
                reinterpret_cast<const sockaddr*>(&Dest), sizeof(Dest));
            if (Sent != static_cast<decltype(Sent)>(Packet.size()))
                return false;
            PacketsSent_.fetch_add(1, std::memory_order_relaxed);
            return true;
        }

        void Close()
        {
            if (!Stopped_.exchange(true, std::memory_order_acq_rel))
            {
                Ready_.store(false, std::memory_order_release);
                NativeSock_.store(0, std::memory_order_release);
                asio::post(Strand_,
                    [this]()
                    {
                        ProbeTimer_.cancel();
                        boost::system::error_code Ec;
                        Socket_.close(Ec);
                        WorkGuard_.reset();
                    });
            }
            std::thread ToJoin;
            {
                std::scoped_lock Guard(WorkerMutex_);
                if (Worker_.joinable() && Worker_.get_id() != std::this_thread::get_id())
                    ToJoin = std::move(Worker_);
            }
            if (ToJoin.joinable())
                ToJoin.join();
        }

        asio::io_context PrivateIo_;
        asio::executor_work_guard<asio::io_context::executor_type> WorkGuard_;
        asio::strand<asio::io_context::executor_type> Strand_;
        udp::socket Socket_;
        asio::steady_timer ProbeTimer_;
        std::mutex WorkerMutex_;
        std::thread Worker_;
        std::atomic<std::uintptr_t> NativeSock_{0};
        std::atomic<std::uint64_t> ActivePeerPacked_{0};
        std::atomic<std::uint64_t> LastPongMs_{0};
        std::uint64_t Key0_ = 0;
        std::uint64_t Key1_ = 0;
        std::uint16_t LocalPort_ = 0;
        std::chrono::steady_clock::time_point Origin_;
        std::vector<udp::endpoint> Candidates_;
        udp::endpoint ActivePeer_;
        std::atomic_bool Ready_{false};
        std::atomic_bool Stopped_{false};
        std::atomic<std::uint32_t> InputSeq_{0};
        std::atomic<std::uint32_t> PingSeq_{0};
        std::atomic<std::uint32_t> InputRttUs_{0xFFFFFFFFu};
        std::atomic<std::uint64_t> PacketsSent_{0};
    };

    FastInputSender::FastInputSender(asio::io_context& Io, const FastInputOfferInfo& Offer,
        std::vector<Address> HostCandidates)
        : State_(std::make_shared<Impl>(Io, Offer, std::move(HostCandidates)))
    {
        State_->Start();
    }

    FastInputSender::~FastInputSender()
    {
        Close();
    }

    auto FastInputSender::LocalPort() const noexcept -> std::uint16_t
    {
        return State_ ? State_->LocalPort_ : 0;
    }

    auto FastInputSender::Ready() const noexcept -> bool
    {
        return State_ && State_->Ready_.load(std::memory_order_acquire);
    }

    auto FastInputSender::InputRttMs() const noexcept -> double
    {
        if (!State_)
            return -1.0;
        const std::uint32_t Us = State_->InputRttUs_.load(std::memory_order_relaxed);
        return Us == 0xFFFFFFFFu ? -1.0 : static_cast<double>(Us) / 1000.0;
    }

    auto FastInputSender::PacketsSent() const noexcept -> std::uint64_t
    {
        return State_ ? State_->PacketsSent_.load(std::memory_order_relaxed) : 0;
    }

    auto FastInputSender::TrySend(const Input& Event, std::uint16_t DisplayId) noexcept -> bool
    {
        return State_ && State_->TrySend(Event, DisplayId);
    }

    void FastInputSender::Close()
    {
        if (State_)
            State_->Close();
    }

} // namespace lr::media
