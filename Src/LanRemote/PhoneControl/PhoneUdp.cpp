#include "PhoneUdp.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <stdexcept>

namespace lr::phone::detail
{
    namespace
    {
        constexpr unsigned Shard = 1200;
        constexpr unsigned Group = 8;
        constexpr unsigned Limit = 2 * 1024 * 1024;
        constexpr unsigned Audio = 0x80000000;
        constexpr unsigned Heartbeat = 0x40000000;
        constexpr unsigned Mask = 0x3fffffff;
        using Clock = std::chrono::steady_clock;
        using namespace std::chrono_literals;

        auto Word(const std::uint8_t* P) -> unsigned
        {
            return (unsigned(P[0]) << 24) | (unsigned(P[1]) << 16) | (unsigned(P[2]) << 8) | P[3];
        }

        // 同一序号的解密只在帧完整后进行。序号是 GCM nonce 的一部分。
        struct Frame
        {
            unsigned Id = 0;
            unsigned Total = 0;
            unsigned Count = 0;
            unsigned Received = 0;
            unsigned Fixed = 0;
            Bytes Data;
            Bytes Parity;
            Bytes Present;
            Bytes Plain;
            Clock::time_point Since{};
            bool Complete = false;

            auto Start(unsigned Seq, unsigned Size) -> void
            {
                Id = Seq;
                Total = Size;
                Count = (Total + Shard - 1) / Shard;
                Received = Fixed = 0;
                Complete = false;
                Since = Clock::now();
                const auto Groups = (Count + Group - 1) / Group;
                Data.resize(Count * Shard);
                Parity.resize(Groups * Shard);
                Present.assign(Count + Groups, 0);
            }

            auto Accept(unsigned Index, bool Check, std::span<const std::uint8_t> Body) -> bool
            {
                const auto Block = Check ? Index : Index / Group;
                const auto Slot = Check ? Count + Block : Index;
                const auto Begin = Block * Group;
                const auto End = std::min(Count, Begin + Group);
                if (Complete || Present[Slot])
                    return false;
                Present[Slot] = 1;
                auto* Dest = Check ? Parity.data() + Block * Shard : Data.data() + Index * Shard;
                std::memcpy(Dest, Body.data(), Body.size());
                if (!Check)
                {
                    ++Received;
                    if (Body.size() < Shard)
                        std::memset(Dest + Body.size(), 0, Shard - Body.size());
                }
                if (Received != Count && Present[Count + Block])
                {
                    unsigned Missing = End;
                    for (auto I = Begin; I < End; ++I)
                    {
                        if (Present[I])
                            continue;
                        if (Missing != End)
                            return false;
                        Missing = I;
                    }
                    if (Missing != End)
                    {
                        auto* Target = Data.data() + Missing * Shard;
                        std::memcpy(Target, Parity.data() + Block * Shard, Shard);
                        for (auto I = Begin; I < End; ++I)
                        {
                            if (I == Missing)
                                continue;
                            const auto* Part = Data.data() + I * Shard;
                            for (unsigned J = 0; J < Shard; ++J)
                                Target[J] ^= Part[J];
                        }
                        Present[Missing] = 1;
                        ++Received;
                        ++Fixed;
                    }
                }
                return Received == Count;
            }
        };
    } // namespace

    struct PhoneUdp::State
    {
        SOCKET Socket = INVALID_SOCKET;
        Feedback Send;
        Key32 Key{};
        std::array<std::uint8_t, 16> Answer{};
        std::array<std::uint8_t, 16 + Shard> Packet{};
        std::array<Frame, 5> Video;
        Frame Sound;
        Frame Pulse;
        unsigned LastAudio = 0;
        unsigned LastVideo = 0;
        unsigned LastPulse = 0;
        unsigned Fixed = 0;
        unsigned Missing = 0;
        bool Confirmed = false;
        bool Enabled = false;
        bool WaitingKey = true;
        Clock::time_point LastPacket{};
        Clock::time_point LastKey{};
        Clock::time_point StartWait{};
        Clock::time_point LastFrame{};

        auto Close() -> void
        {
            if (Socket != INVALID_SOCKET)
                closesocket(std::exchange(Socket, INVALID_SOCKET));
            Key.fill(0);
            Enabled = false;
        }

        auto Revert() -> void
        {
            Close();
            Send(0);
        }

        auto Offer(SOCKET Direct, std::span<const std::uint8_t> Body) -> void
        {
            sockaddr_in Peer{};
            int Size = sizeof(Peer);
            if (Socket != INVALID_SOCKET || getpeername(Direct, reinterpret_cast<sockaddr*>(&Peer), &Size) ||
                Peer.sin_family != AF_INET || !(Body[1] | Body[2]))
                return;
            Peer.sin_port = htons(static_cast<unsigned short>(Body[1] * 256 + Body[2]));
            Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (Socket == INVALID_SOCKET)
                return;
            const int Buffer = 2 * 1024 * 1024;
            setsockopt(Socket, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&Buffer), sizeof(Buffer));
            std::copy_n(Body.data() + 3, Key.size(), Key.begin());
            std::copy_n(Body.data() + 51, Answer.size(), Answer.begin());
            LastPacket = Clock::now();
            if (connect(Socket, reinterpret_cast<const sockaddr*>(&Peer), sizeof(Peer)) ||
                send(Socket, reinterpret_cast<const char*>(Body.data() + 35), 16, 0) != 16)
            {
                Revert();
            }
        }

        auto NeedKey(Clock::time_point Now) -> void
        {
            if (!WaitingKey)
                StartWait = Now;
            WaitingKey = true;
            if (Now - LastKey >= 200ms)
            {
                LastKey = Now;
                Send(3);
            }
        }

        // Only authenticated frames can advance sequence numbers or trigger a sync request.
        auto Deliver(Bytes& Out, Clock::time_point Now) -> bool
        {
            while (true)
            {
                Frame* First = nullptr;
                for (auto& Candidate : Video)
                {
                    if (!Candidate.Complete)
                        continue;
                    if (Candidate.Id <= LastVideo)
                        Candidate.Complete = false;
                    else if (!First || Candidate.Id < First->Id)
                        First = &Candidate;
                }
                if (!First)
                    return false;
                auto& Item = *First;
                const bool Bundle = Item.Plain[0] == MsgVideoBundle;
                const bool KeyFrame = Bundle || (Item.Plain[1] & 2);
                if (Item.Id != LastVideo + 1 && !KeyFrame && Now - Item.Since < 12ms)
                    return false;
                if (Item.Id > LastVideo + 1)
                {
                    Missing += Item.Id - LastVideo - 1;
                    if (!KeyFrame)
                        NeedKey(Now);
                }
                LastVideo = Item.Id;
                Item.Complete = false;
                if (WaitingKey && !KeyFrame)
                {
                    NeedKey(Now);
                    continue;
                }
                WaitingKey = false;
                LastFrame = Now;
                Out.swap(Item.Plain);
                return true;
            }
        }

        auto Parse(int Length, Bytes& Out, Clock::time_point Now) -> bool
        {
            if (Length <= 16 || Word(Packet.data()) != 0x4c525501)
                return false;
            const auto Seq = Word(Packet.data() + 4);
            const auto Total = Word(Packet.data() + 8);
            const auto Kind = Seq & ~Mask;
            const auto Id = Seq & Mask;
            if (!Id || Total < 17 || Total > Limit || (Kind && Total > 8192))
                return false;
            const unsigned Index = (Packet[12] & 127u) * 256 + Packet[13];
            const bool Check = (Packet[12] & 128) != 0;
            const unsigned Count = (Total + Shard - 1) / Shard;
            if (Index >= (Check ? (Count + Group - 1) / Group : Count))
                return false;
            const auto BytesHere = Check ? Shard : std::min(Shard, Total - Index * Shard);
            if (static_cast<unsigned>(Length) != 16 + BytesHere)
                return false;

            Frame* Slot = nullptr;
            if (!Kind && Id > LastVideo)
                Slot = &Video[Id % Video.size()];
            if (Kind == Audio && Id > LastAudio)
                Slot = &Sound;
            if (Kind == Heartbeat && Id > LastPulse)
                Slot = &Pulse;
            if (!Slot || Slot->Complete)
                return false;
            if (Slot->Id != Id)
                Slot->Start(Id, Total);
            if (Slot->Total != Total || !Slot->Accept(Index, Check, {Packet.data() + 16, BytesHere}))
                return false;
            std::uint8_t Type;
            try
            {
                Type = DecryptGcmFrameInto(Key, Seq, {Slot->Data.data(), Total}, Slot->Plain);
            }
            catch (const std::runtime_error&)
            {
                Slot->Id = 0;
                return false;
            }
            LastPacket = Now;
            Fixed += Slot->Fixed;
            if (Type == MsgMediaPath && Kind == Heartbeat)
            {
                LastPulse = Id;
                // 音频或小心跳可达，但大包持续丢失时，也要能回到 TCP。静止桌面没有新帧则不误判。
                if (Slot->Plain.size() == 5 && Word(Slot->Plain.data() + 1) > LastVideo && !WaitingKey &&
                    Now - LastFrame > 500ms)
                {
                    NeedKey(Now);
                }
                return false;
            }
            if (Type == MsgAudioFrame && Kind == Audio)
            {
                LastAudio = Id;
                Out.swap(Slot->Plain);
                return true;
            }
            if (!Kind &&
                ((Type == MsgVideoFrame && Slot->Plain.size() > 15) ||
                    (Type == MsgVideoBundle && Slot->Plain.size() > 34)))
            {
                Slot->Complete = true;
                return Deliver(Out, Now);
            }
            return false;
        }
    };

    PhoneUdp::PhoneUdp(Feedback Send) : State_(std::make_unique<State>())
    {
        State_->Send = std::move(Send);
    }

    PhoneUdp::~PhoneUdp()
    {
        State_->Close();
    }

    auto PhoneUdp::Control(SOCKET Direct, std::span<const std::uint8_t> Body) -> void
    {
        auto& S = *State_;
        if (Body.size() == 67 && Body[0] == 1)
        {
            S.Offer(Direct, Body);
        }
        else if (Body.size() == 1 && Body[0] == 2 && S.Confirmed && S.Socket != INVALID_SOCKET)
        {
            S.Enabled = true;
            S.StartWait = S.LastKey = S.LastPacket = Clock::now();
        }
        else if (Body.size() == 1 && !Body[0])
        {
            S.Close();
        }
    }

    auto PhoneUdp::Poll(SOCKET Direct, Bytes& Plain) -> Result
    {
        auto& S = *State_;
        if (S.Socket == INVALID_SOCKET)
            return Result::Tcp;
        const auto Now = Clock::now();
        if (S.Enabled && S.Deliver(Plain, Now))
            return Result::Media;
        if (Now - S.LastPacket > (S.Enabled ? 2600ms : 1600ms) ||
            (S.Enabled && S.WaitingKey && Now - S.StartWait > 1200ms))
        {
            S.Revert();
            return Result::Again;
        }
        if (S.Enabled && S.WaitingKey && Now - S.LastKey >= 250ms)
        {
            S.LastKey = Now;
            S.Send(3);
        }
        fd_set Ready{};
        FD_ZERO(&Ready);
        FD_SET(Direct, &Ready);
        FD_SET(S.Socket, &Ready);
        timeval Timeout{0, 12000};
        const int Status = select(0, &Ready, nullptr, nullptr, &Timeout);
        if (Status == SOCKET_ERROR)
            return Result::Closed;
        if (!Status)
            return Result::Again;
        if (FD_ISSET(Direct, &Ready))
            return Result::Tcp;
        const int Size =
            recv(S.Socket, reinterpret_cast<char*>(S.Packet.data()), static_cast<int>(S.Packet.size()), 0);
        if (Size == SOCKET_ERROR)
        {
            if (WSAGetLastError() != WSAEMSGSIZE)
                S.Revert();
            return Result::Again;
        }
        if (!S.Confirmed && Size == 16 && std::equal(S.Answer.begin(), S.Answer.end(), S.Packet.begin()))
        {
            S.Confirmed = true;
            S.Send(2);
            return Result::Again;
        }
        return S.Enabled && S.Parse(Size, Plain, Clock::now()) ? Result::Media : Result::Again;
    }

    auto PhoneUdp::Active() const -> bool
    {
        return State_->Enabled;
    }

    auto PhoneUdp::Repairs() const -> unsigned
    {
        return State_->Fixed;
    }

    auto PhoneUdp::Losses() const -> unsigned
    {
        return State_->Missing;
    }
} // namespace lr::phone::detail
