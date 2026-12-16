#include <LanRemote/Controller/Viewer.hpp>

#include <LanRemote/Core/Authorization.hpp>
#include <LanRemote/Core/Detail/WireCodec.hpp>
#include <LanRemote/Signaling/Control.hpp>

#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

namespace lr::viewer
{
    namespace
    {

        using namespace std::chrono_literals;
        constexpr auto WireWait = 4s;
        constexpr auto SetupWait = 9s;
        constexpr auto ConfirmWait = 35s;
        constexpr auto RecoverWait = 25s;

        const char* RejectionText(Rejection Reason)
        {
            switch (Reason)
            {
            case Rejection::Untrusted:
                return "the other device revoked trust";
            case Rejection::Expired:
                return "pairing code expired or already used";
            case Rejection::Declined:
                return "connection declined or confirmation timed out";
            case Rejection::Busy:
                return "the other device is busy";
            case Rejection::Unavailable:
                return "the other desktop or its media backend is unavailable";
            case Rejection::Display:
                return "the host display does not support the requested video";
            case Rejection::Codec:
                return "the host encoder is unavailable";
            case Rejection::VirtualDisplay:
                return "the host virtual display is unavailable";
            case Rejection::Hdr:
                return "the host display does not have active HDR";
            case Rejection::Monitor:
                return "the selected host display is unavailable";
            default:
                return "the other device rejected the request";
            }
        }

        struct Rejected : ProtocolError
        {
            explicit Rejected(Rejection Reason) : ProtocolError(RejectionText(Reason)), Reason(Reason)
            {
            }

            Rejection Reason;
        };

        struct MediaDisconnected : std::runtime_error
        {
            using std::runtime_error::runtime_error;
        };

        // One coroutine owns all TLS operations on this channel, including the final close frame.
        struct Operation
        {
            Operation(asio::io_context& Io, TlsContext& Tls, Digest Peer)
                : Fingerprint(Peer), Wire(std::make_shared<ControlChannel>(Io.get_executor(), Tls, false)),
                  Timer(Io)
            {
            }

            Digest Fingerprint;
            std::shared_ptr<ControlChannel> Wire;
            asio::steady_timer Timer;
            std::unique_ptr<media::Endpoint> Endpoint;
            std::optional<Digest> Resume;
            std::optional<Clock::time_point> RecoverUntil;
            bool Cancelled = false;
            bool GracefulClose = false;

            ControlChannel::Duration Timeout(ControlChannel::Duration Requested) const
            {
                if (Cancelled)
                    throw ProtocolError("operation cancelled");
                if (!RecoverUntil)
                    return Requested;
                const auto Remaining = *RecoverUntil - Clock::now();
                if (Remaining <= Clock::duration::zero())
                    throw ProtocolError("timed out reconnecting to the paired device");
                return std::min(Requested, std::chrono::ceil<ControlChannel::Duration>(Remaining));
            }

            void Check() const
            {
                (void)Timeout(0ms);
            }

            asio::awaitable<void> Authenticate(IPv4 Local, Address Remote)
            {
                co_await Wire->Connect(Local, Remote, Timeout(WireWait));
                const auto Id = co_await Wire->Handshake([Pin = Fingerprint](const Digest& Got)
                    { return Got == Pin; }, Timeout(WireWait));
                Check();
                if (Id != Fingerprint)
                    throw ProtocolError("unexpected peer certificate");
            }

            asio::awaitable<void> Write(Kind Kind, Bytes Body)
            {
                co_await Wire->Write(Kind, std::move(Body), Timeout(WireWait));
                Check();
            }

            asio::awaitable<Message> Read(ControlChannel::Duration WaitFor)
            {
                auto Reply = co_await Wire->Read(Timeout(WaitFor));
                Check();
                if (Reply.Kind == Kind::Reject)
                {
                    if (Reply.Body.size() != 1)
                        throw ProtocolError("invalid rejection");
                    throw Rejected(static_cast<Rejection>(Reply.Body.front()));
                }
                co_return Reply;
            }

            asio::awaitable<void> Wait(std::chrono::milliseconds Duration)
            {
                Timer.expires_after(Timeout(Duration));
                co_await Timer.async_wait(asio::use_awaitable);
                Check();
            }
        };

        std::array<std::uint64_t, 4> ReadHeartbeat(const Message& Reply, bool Advanced, unsigned EncoderLimit,
            unsigned NetworkLimit)
        {
            if (Reply.Kind != Kind::Pong || Reply.Body.size() != (Advanced ? 32u : 16u))
                throw ProtocolError("invalid heartbeat statistics");
            std::array<std::uint64_t, 4> Totals{};
            for (std::size_t I = 0; I < Reply.Body.size() / 8; ++I)
                Totals[I] = detail::ReadBe64(Reply.Body.data() + 8 * I);
            if (Advanced && (Totals[2] < 500 || Totals[2] > EncoderLimit || Totals[3] > NetworkLimit))
                throw ProtocolError("invalid rate feedback");
            return Totals;
        }

        bool TlsFailure(const ControlChannel& Wire, const boost::system::system_error& Error)
        {
            return Wire.IdentityRejected() || Error.code().category() == asio::error::get_ssl_category();
        }

    } // namespace

    struct Client::State
    {
        explicit State(lr::viewer::Options Config)
            : Options(std::move(Config)), Trust(std::move(Options.Peers)), Tls(Options.Identity, false)
        {
            Options.Name = CleanName(Options.Name);
            Published.Peers = Trust.Peers();
        }

        lr::viewer::Options Options;
        TrustRegistry Trust;
        TlsContext Tls;
        asio::io_context Io;
        asio::executor_work_guard<asio::io_context::executor_type> Work = asio::make_work_guard(Io);
        std::thread Worker;
        std::shared_ptr<Operation> Active;
        SessionStateMachine Machine;
        std::deque<Digest> PairReceipts;
        bool Closing = false;
        bool TrustSavePending = false;
        Snapshot Live, Published;
        mutable std::mutex SnapshotMutex;

        std::mutex InputMutex;
        std::vector<Input> PendingInput, SendingInput;
        std::uint64_t InputGeneration = 0;
        std::optional<Digest> InputPeer;
        bool InputScheduled = false, InputOverflow = false;

        void Publish(bool Notify = true)
        {
            Live.Phase = Machine.CurrentPhase();
            Live.Generation = Live.Phase == Phase::Disconnected ? 0 : Machine.Generation();
            if (!Live.Adding && Live.Status != "paired")
                Live.PairedDevice.clear();
            // Live 只保存会话字段。单个服务线程发布，读取者始终得到含有完整配对列表的快照。
            auto Next = Live;
            const bool Changed = Next.PeerRevision != Published.PeerRevision;
            if (Changed)
            {
                Next.Peers = Trust.Peers();
            }
            {
                std::scoped_lock Lock(SnapshotMutex);
                if (!Changed)
                {
                    Next.Peers.swap(Published.Peers);
                }
                Published = std::move(Next);
            }
            if (Notify && Options.Changed && !Closing)
            {
                try
                {
                    Options.Changed();
                }
                catch (...)
                { /* Notification is advisory. */
                }
            }
        }

        void Post(std::function<void()> Command)
        {
            asio::post(Io,
                [this, Command = std::move(Command)]
                {
                    if (Closing)
                        return;
                    try
                    {
                        Command();
                    }
                    catch (const std::exception& E)
                    {
                        Live.Status = E.what();
                        Publish();
                    }
                    catch (...)
                    {
                        Live.Status = "viewer operation failed";
                        Publish();
                    }
                });
        }

        void Phase(Phase Next)
        {
            if (!Machine.Transition(Next))
                throw std::logic_error("invalid viewer session transition");
            Publish();
        }

        IPv4 LocalFor(Address Remote) const
        {
            constexpr IPv4 Loopback{0x7f000001};
            if (!Remote.Port || (!Remote.Ip.IsLocalRange() && Remote.Ip != Loopback))
                throw ProtocolError("a LAN IPv4 address and an explicit port are required");
            const auto Local = Options.LocalAddress ? Options.LocalAddress(Remote.Ip) : std::nullopt;
            if (!Local || (Remote.Ip == Loopback ? *Local != Loopback : !Local->IsLocalRange()))
                throw ProtocolError("address not on an active LAN interface");
            return *Local;
        }

        void Save(const TrustRegistry& Next)
        {
            if (!Options.Persist)
                throw std::runtime_error("trusted device storage is unavailable");
            Options.Persist(Next.Peers());
            TrustSavePending = false;
        }

        void Remember(Peer Peer)
        {
            auto Next = Trust;
            if (const auto* Existing = Next.Find(Peer.Fingerprint))
            {
                Peer.Direct = Existing->Direct;
                Next.Revoke(Peer.Fingerprint);
            }
            Next.Add(std::move(Peer));
            Save(Next);
            Trust = std::move(Next);
            ++Live.PeerRevision;
        }

        // Also called by the submitting thread so events cannot join a previously posted
        // input batch after the UI has requested disconnect or revoked this particular peer.
        void CancelInput(std::optional<Digest> Peer = {})
        {
            std::scoped_lock Lock(InputMutex);
            if (Peer && Peer != InputPeer)
                return;
            InputPeer.reset();
            InputGeneration = 0;
        }

        void DropMedia(Operation& Op)
        {
            {
                std::scoped_lock Lock(InputMutex);
                InputGeneration = 0;
                PendingInput.clear();
                InputOverflow = false;
            }
            if (Op.Endpoint && Machine.CurrentPhase() == Phase::Streaming)
            {
                try
                {
                    Op.Endpoint->Send({InputKind::Release});
                }
                catch (...)
                { /* The host also releases held input on control channel loss. */
                }
            }
            Op.Endpoint.reset();
            Live.Video = {};
        }

        void Stop(bool Graceful)
        {
            if (!Active)
                return;
            auto Op = std::exchange(Active, {});
            Op->GracefulClose = Graceful && Machine.CurrentPhase() == Phase::Streaming && Op->Wire->Open();
            Op->Cancelled = true;
            Op->Resume.reset();
            DropMedia(*Op);
            Op->Timer.cancel();
            if (!Op->GracefulClose)
                Op->Wire->Close();
            if (Machine.CurrentPhase() != Phase::Disconnected)
                Machine.Disconnect();
            Live.Peer.clear();
            Live.Adding = false;
        }

        void Shutdown()
        {
            Closing = true;
            Stop(false);
            Work.reset();
        }

        asio::awaitable<void> Run(std::shared_ptr<Operation> Op, asio::awaitable<void> Task)
        {
            try
            {
                Op->Check();
                co_await std::move(Task);
            }
            catch (const std::exception& E)
            {
                if (Active == Op)
                    Live.Status = E.what();
            }
            catch (...)
            {
                if (Active == Op)
                    Live.Status = "viewer operation failed";
            }
            if (Active == Op)
            {
                Stop(false);
                Publish();
            }
            if (Op->GracefulClose && Op->Wire->Open())
            {
                try
                {
                    co_await Op->Wire->Write(Kind::Close, {}, 1s);
                }
                catch (const std::exception&)
                {
                }
            }
            Op->Wire->Close();
        }

        std::shared_ptr<Operation> Begin(Digest Id)
        {
            if (Active)
                throw ProtocolError("another operation is in progress");
            if (Id == Options.Identity.Fingerprint)
                throw ProtocolError("cannot connect to the local device identity");
            Active = std::make_shared<Operation>(Io, Tls, Id);
            {
                std::scoped_lock Lock(InputMutex);
                InputPeer = Id;
            }
            Live.Status.clear();
            Live.PairedDevice.clear();
            return Active;
        }

        asio::awaitable<void> AddPeer(Operation& Op, PairCode Code)
        {
            if (Code.HubCertificate)
                throw ProtocolError("a LAN LR1 pairing code is required");
            if (!Options.Persist)
                throw ProtocolError("trusted device storage is unavailable");
            Digest Receipt{};
            if (!SHA256(Code.Token.data(), Code.Token.size(), Receipt.data()))
                throw ProtocolError("pairing code verification unavailable");
            if (std::ranges::find(PairReceipts, Receipt) != PairReceipts.end())
                throw ProtocolError("pairing code already used");
            const auto Deadline = PairTokenDeadline(Code.Token);
            try
            {
                co_await Op.Authenticate(LocalFor(Code.Address), Code.Address);
            }
            catch (const boost::system::system_error& E)
            {
                if (TlsFailure(*Op.Wire, E))
                    throw ProtocolError("the certificate does not match the pairing code");
                if (Deadline && *Deadline <= std::chrono::system_clock::now())
                    throw ProtocolError("pairing code passed its advertised deadline");
                throw;
            }
            co_await Op.Write(Deadline ? Kind::PairNamed : Kind::Pair,
                MakePairRequest(Options.Name, Code.Token));
            Live.Status = "waiting for local confirmation on the other device";
            Publish();
            auto Reply = co_await Op.Read(SetupWait);
            if (Reply.Kind != Kind::Pending && Reply.Kind != Kind::Paired)
                throw ProtocolError("invalid pairing response");
            if (PairReceipts.size() == 32)
                PairReceipts.pop_front();
            PairReceipts.push_back(Receipt);
            if (Reply.Kind == Kind::Pending)
            {
                if (!Reply.Body.empty())
                {
                    const auto Name = String(Reply.Body);
                    if (!Deadline || Name.size() > 96 || CleanName(Name) != Name)
                        throw ProtocolError("invalid pairing device name");
                    Live.PairedDevice = Name;
                    Live.Status = "waiting for local confirmation: " + Name;
                    Publish();
                }
                Reply = co_await Op.Read(ConfirmWait + SetupWait);
            }
            if (Reply.Kind != Kind::Paired)
                throw ProtocolError("invalid pairing response");
            auto [Name, Port] = ReadPaired(Reply.Body);
            if (!Live.PairedDevice.empty() && Live.PairedDevice != Name)
                throw ProtocolError("pairing device name changed");
            Remember({Code.Fingerprint, Name, {Code.Address.Ip, Port}, false});
            Live.PairedDevice = std::move(Name);
            Live.Status = "paired";
        }

        void Pair(PairCode Code)
        {
            auto Op = Begin(Code.Fingerprint);
            Live.Adding = true;
            Publish();
            asio::co_spawn(Io, Run(Op, AddPeer(*Op, Code)), asio::detached);
        }

        asio::awaitable<void> StartMedia(Operation& Op, media::Options Config)
        {
            Op.Check();
            Op.Endpoint = std::make_unique<media::Endpoint>(std::move(Config));
            Op.Endpoint->Start();
            const auto Offer = co_await Op.Read(SetupWait);
            if (Offer.Kind != Kind::Offer)
                throw ProtocolError("expected WebRTC offer");
            Op.Endpoint->SetRemote(String(Offer.Body));
            auto Started = Clock::now();
            bool Answered = false;
            for (;;)
            {
                if (Answered)
                {
                    Op.Endpoint->Poll();
                    if (Op.Endpoint->Connected() && Op.Endpoint->DataReady() && Op.Endpoint->HasVideoFrame())
                        co_return;
                }
                else if (auto Answer = Op.Endpoint->LocalDescription())
                {
                    co_await Op.Write(Kind::Answer, ToBytes(*Answer));
                    Started = Clock::now();
                    Answered = true;
                    continue;
                }
                const auto Elapsed = Clock::now() - Started;
                if (Elapsed >= SetupWait)
                    throw std::runtime_error(Answered ? "timed out waiting for video or input channel"
                                                      : "WebRTC ICE gathering timed out");
                // 仅在两阶段各自的启动窗口内缩短等待，慢连接保留原来的检查频率。
                co_await Op.Wait(Elapsed < 100ms ? 2ms : 20ms);
            }
        }

        void StartStreaming(Operation& Op, Address Address, media::Stats Stats)
        {
            Op.Check();
            const auto* Known = Trust.Find(Op.Fingerprint);
            if (!Known)
                throw ProtocolError("device trust was revoked");
            Live.Status.clear();
            if (Known->Address != Address)
            {
                try
                {
                    Remember({Op.Fingerprint, Known->Name, Address, Known->Direct});
                }
                catch (const std::exception&)
                {
                    Live.Status = "connected but the updated address could not be saved";
                }
            }
            Op.Check();
            Op.RecoverUntil.reset();
            Live.Video = std::move(Stats);
            {
                std::scoped_lock Lock(InputMutex);
                if (InputPeer == Op.Fingerprint)
                    InputGeneration = Machine.Generation();
            }
            Phase(Phase::Streaming);
        }

        asio::awaitable<void> ViewOnce(Operation& Op, Address Address, VideoConfig Video, void* Window)
        {
            const bool Av1 = Video.Codec == VideoCodec::Av1;
            const bool Advanced = UsesAdvancedVideo(Video);
            const ConnectRequest Request{Video, Op.Resume, MediaRoute::Lan};
            auto Body = Advanced ? MakeAdvancedConnect(Request) : MakeConnect(Request);
            if (Av1 && !media::SupportsAv1Video(false, Video.MaxWidth, Video.MaxHeight))
                throw std::runtime_error("the local AV1 hardware decoder is unavailable");
            co_await Op.Authenticate(LocalFor(Address), Address);
            co_await Op.Write(Advanced ? Kind::ConnectAdvanced
                    : Av1              ? Kind::ConnectAv1
                                       : Kind::Connect,
                std::move(Body));
            const auto PrepareWait = Advanced ? SetupWait + 4s : SetupWait;
            auto Reply = co_await Op.Read(PrepareWait);
            if (Reply.Kind == Kind::Pending && Reply.Body.empty())
            {
                Phase(Phase::Confirmation);
                Reply = co_await Op.Read(ConfirmWait + PrepareWait);
            }
            if (Reply.Kind != (Advanced ? Kind::AcceptedAdvanced : Av1 ? Kind::AcceptedAv1 : Kind::Accepted))
                throw ProtocolError("invalid connection response");
            const auto Accepted = Advanced ? ReadAdvancedAccepted(Reply.Body, Video.Codec)
                                           : ReadAccepted(Reply.Body, Video.Codec);
            if (Accepted.Width > Video.MaxWidth || Accepted.Height > Video.MaxHeight ||
                Accepted.Fps > Video.Fps || Accepted.Kbps > Video.Kbps ||
                Accepted.Color == VideoColor::Hdr10 ||
                (Video.NetworkKbps && Accepted.EncoderLimitKbps > Video.NetworkKbps))
                throw ProtocolError("the negotiated video profile exceeds the requested settings");

            Op.Resume = Accepted.Resume;
            Phase(Phase::Negotiating);
            Op.Check();
            media::Options Config{};
            Config.Video = Video;
            Config.Video.MaxWidth = Accepted.Width;
            Config.Video.MaxHeight = Accepted.Height;
            Config.Video.Fps = Accepted.Fps;
            Config.Video.Kbps = Accepted.Kbps;
            Config.Video.Color = Accepted.Color;
            Config.ExactVideo = Advanced;
            Config.EncoderLimitKbps = Accepted.EncoderLimitKbps;
            Config.Local = {Op.Wire->Socket().local_endpoint().address().to_v4().to_uint()};
            Config.Peer = {Op.Wire->Socket().remote_endpoint().address().to_v4().to_uint()};
            Config.Ice.Route = MediaRoute::Lan;
            Config.VideoWindow = Window;
            co_await StartMedia(Op, std::move(Config));

            std::optional<std::array<std::uint64_t, 4>> PreviousRemote;
            std::optional<Clock::time_point> MissingRtpSince;
            for (;;)
            {
                Op.Check();
                Op.Endpoint->Poll();
                if (!Op.Endpoint->Connected() || !Op.Endpoint->DataReady())
                    throw MediaDisconnected("WebRTC disconnected");
                co_await Op.Write(Kind::Ping, {});
                const auto Pong = co_await Op.Read(WireWait);
                if (Pong.Kind == Kind::Close && Pong.Body.empty())
                {
                    Live.Status = "the other device ended the session";
                    co_return;
                }
                const auto Remote =
                    ReadHeartbeat(Pong, Advanced, Accepted.EncoderLimitKbps, Video.NetworkKbps);
                auto Stats = Op.Endpoint->ReadStats();
                if (!PreviousRemote)
                {
                    // The Windows host answers its first ping after enabling its input permit.
                    StartStreaming(Op, Address, std::move(Stats));
                }
                else
                {
                    const bool Missing = Remote[0] > (*PreviousRemote)[0] &&
                        Remote[1] > (*PreviousRemote)[1] && Stats.Frames == Live.Video.Frames &&
                        Stats.RtpBytes == Live.Video.RtpBytes;
                    if (!Missing)
                        MissingRtpSince.reset();
                    else if (!MissingRtpSince)
                        MissingRtpSince = Clock::now();
                    else if (Clock::now() - *MissingRtpSince >= 4s)
                        throw MediaDisconnected("media packets stopped while the sender was active");
                    Live.Video = std::move(Stats);
                    Publish(Options.NotifyVideoStats);
                }
                PreviousRemote = Remote;
                co_await Op.Wait(750ms);
            }
        }

        asio::awaitable<void> ViewPeer(Operation& Op, Address Address, VideoConfig Video, void* Window)
        {
            for (;;)
            {
                Op.Check();
                if (!Trust.Find(Op.Fingerprint))
                    throw ProtocolError("device trust was revoked");
                try
                {
                    co_await ViewOnce(Op, Address, Video, Window);
                    co_return;
                }
                catch (const boost::system::system_error& E)
                {
                    Op.Check();
                    if (TlsFailure(*Op.Wire, E))
                        throw ProtocolError("the other device certificate changed or trust was revoked");
                    if (!Op.Resume)
                        throw;
                    Live.Status = "the signaling connection was interrupted";
                }
                catch (const Rejected& E)
                {
                    if (!Op.Resume || E.Reason != Rejection::Busy)
                        throw;
                    Live.Status = E.what();
                }
                catch (const MediaDisconnected& E)
                {
                    Live.Status = E.what();
                }
                Op.Check();
                DropMedia(Op);
                Op.Wire->Close();
                if (!Op.RecoverUntil)
                    Op.RecoverUntil = Clock::now() + RecoverWait;
                Machine.Restart();
                Publish();
                co_await Op.Wait(500ms);
                Op.Wire = std::make_shared<ControlChannel>(Io.get_executor(), Tls, false);
                Phase(Phase::Authenticating);
            }
        }

        void Connect(Digest Id, Address Address, VideoConfig Quality, void* Window)
        {
            const auto* Peer = Trust.Find(Id);
            if (!Peer)
                throw ProtocolError("device must be paired before connection");
            if (Address == lr::Address{})
                Address = Peer->Address;
            if (Peer->HubCertificate && Address == Peer->Address)
                throw ProtocolError("a direct LAN address is required");
            auto Op = Begin(Id);
            Live.Peer = Peer->Name;
            Phase(Phase::Authenticating);
            asio::co_spawn(Io, Run(Op, ViewPeer(*Op, Address, Quality, Window)), asio::detached);
        }

        void Disconnect()
        {
            if (!Active)
                return;
            Live.Status = Live.Adding ? "pairing cancelled" : "disconnected";
            Live.PairedDevice.clear();
            Stop(true);
            Publish();
        }

        void Revoke(Digest Id)
        {
            const bool Current = Active && Active->Fingerprint == Id;
            if (Current)
                Stop(true);
            const bool Removed = Trust.Revoke(Id);
            if (Removed)
            {
                ++Live.PeerRevision;
                TrustSavePending = true;
            }
            if (!Active)
            {
                Live.PairedDevice.clear();
                if (Removed || TrustSavePending)
                    Live.Status = "device trust revoked";
                else if (Current)
                    Live.Status = "pairing cancelled";
            }
            if (TrustSavePending)
            {
                try
                {
                    Save(Trust);
                }
                catch (const std::exception& E)
                {
                    throw std::runtime_error(
                        std::string("device trust removed locally but revocation could not be saved: ") +
                        E.what());
                }
            }
            Publish();
        }

        void EnqueueInput(Input Event, std::uint64_t Generation)
        {
            if (!Generation || !IsValidInput(Event))
                return;
            std::scoped_lock Lock(InputMutex);
            if (Generation != InputGeneration || InputOverflow)
                return;
            if (!PendingInput.empty() && PendingInput.back().Kind == InputKind::Move &&
                (Event.Kind == InputKind::Move || Event.Kind == InputKind::Release))
                PendingInput.pop_back();
            if (PendingInput.size() == 1024)
                InputOverflow = true;
            else
                PendingInput.push_back(Event);
            if (!InputScheduled)
            {
                InputScheduled = true;
                asio::post(Io, [this] { DrainInput(); });
            }
        }

        void DrainInput()
        {
            std::uint64_t Generation;
            bool Overflow;
            {
                std::scoped_lock Lock(InputMutex);
                SendingInput.clear();
                SendingInput.swap(PendingInput);
                Generation = InputGeneration;
                Overflow = std::exchange(InputOverflow, false);
                InputScheduled = false;
            }
            if (!Active || Machine.CurrentPhase() != Phase::Streaming || !Machine.Accepts(Generation))
                return;
            try
            {
                for (auto Event : SendingInput)
                {
                    if (Overflow)
                        break;
                    if (Active->Endpoint->Send(Event) == media::InputSendResult::Sent)
                        continue;
                    Overflow = true;
                }
            }
            catch (...)
            {
                Overflow = true;
            }
            if (Overflow)
            {
                Live.Status = "the input channel stopped responding";
                Stop(true);
                Publish();
            }
        }
    };

    Client::Client(Options Options) : Implementation(std::make_shared<State>(std::move(Options)))
    {
        Implementation->Worker = std::thread([State = Implementation] { State->Io.run(); });
    }

    Client::~Client()
    {
        auto* State = Implementation.get();
        if (State->Worker.get_id() == std::this_thread::get_id())
        {
            State->Shutdown();
            State->Worker.detach();
        }
        else
        {
            asio::post(State->Io, [State] { State->Shutdown(); });
            State->Worker.join();
        }
    }

    void Client::Pair(PairCode Code)
    {
        Implementation->Post([State = Implementation.get(), Code] { State->Pair(Code); });
    }

    void Client::Connect(Digest Id, Address Address, VideoConfig Quality, void* Window)
    {
        Implementation->Post([State = Implementation.get(), Id, Address, Quality, Window]
            { State->Connect(Id, Address, Quality, Window); });
    }

    void Client::SendInputEvent(Input Event, std::uint64_t Generation)
    {
        Implementation->EnqueueInput(Event, Generation);
    }

    void Client::Disconnect()
    {
        Implementation->CancelInput();
        Implementation->Post([State = Implementation.get()] { State->Disconnect(); });
    }

    void Client::Revoke(Digest Id)
    {
        Implementation->CancelInput(Id);
        Implementation->Post([State = Implementation.get(), Id] { State->Revoke(Id); });
    }

    Snapshot Client::ReadSnapshot() const
    {
        std::scoped_lock Lock(Implementation->SnapshotMutex);
        return Implementation->Published;
    }

} // namespace lr::viewer
