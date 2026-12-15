/** @file
 * @brief 只在回环上验证手机 UDP 协商、乱序与纠错、参考帧丢失、空闲回退。可选 JVM 互操作。
 */
#include <LanRemote/PhoneControl/Detail/PhoneUdp.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>

namespace
{
    namespace Phone = lr::phone::detail;
    using lr::Bytes;
    using Clock = std::chrono::steady_clock;

    auto Check(bool Ok, const char* Message) -> void
    {
        if (!Ok)
            throw std::runtime_error(Message);
    }

    auto Local(unsigned Port = 0) -> sockaddr_in
    {
        sockaddr_in Address{};
        Address.sin_family = AF_INET;
        Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        Address.sin_port = htons(static_cast<u_short>(Port));
        return Address;
    }

    auto Bound(SOCKET Sock) -> sockaddr_in
    {
        auto Address = Local();
        int Size = sizeof(Address);
        Check(bind(Sock, reinterpret_cast<sockaddr*>(&Address), Size) == 0, "bind");
        Check(getsockname(Sock, reinterpret_cast<sockaddr*>(&Address), &Size) == 0, "name");
        return Address;
    }

    struct Fixture
    {
        SOCKET Direct = socket(AF_INET, SOCK_STREAM, 0);
        SOCKET Peer = INVALID_SOCKET;
        SOCKET Source = socket(AF_INET, SOCK_DGRAM, 0);
        Phone::Key32 Key = Phone::Random32();
        unsigned Signal = 0;
        Phone::PhoneUdp Udp{[this](std::uint8_t Command) { Signal = Command + 1; }};
        Bytes Plain;

        ~Fixture()
        {
            closesocket(Direct);
            closesocket(Peer);
            closesocket(Source);
        }

        auto Setup(bool Block) -> void
        {
            const auto Server = socket(AF_INET, SOCK_STREAM, 0);
            auto Address = Bound(Server);
            Check(listen(Server, 1) == 0, "listen");
            Check(connect(Direct, reinterpret_cast<sockaddr*>(&Address), sizeof(Address)) == 0, "connect");
            Peer = accept(Server, nullptr, nullptr);
            closesocket(Server);
            const auto Port = Bound(Source).sin_port;
            Bytes Offer(67, 42);
            Offer[0] = 1;
            std::memcpy(&Offer[1], &Port, 2);
            std::copy(Key.begin(), Key.end(), Offer.begin() + 3);
            Udp.Control(Direct, Offer);
            if (Block)
                return;
            auto Client = Local();
            int Size = sizeof(Client);
            char Echo[16]{};
            Check(recvfrom(Source, Echo, 16, 0, reinterpret_cast<sockaddr*>(&Client), &Size) == 16, "probe");
            Check(connect(Source, reinterpret_cast<sockaddr*>(&Client), Size) == 0, "UDP connect");
            Check(send(Source, Echo, 16, 0) == 16, "probe reply");
            Check(Udp.Poll(Direct, Plain) == Phone::PhoneUdp::Result::Again && Signal == 3, "confirm");
            Udp.Control(Direct, Bytes{2});
            Check(Udp.Active(), "UDP ready");
        }

        auto Wait(int Millis) -> bool
        {
            const auto Deadline = Clock::now() + std::chrono::milliseconds(Millis);
            do
            {
                const auto Result = Udp.Poll(Direct, Plain);
                if (Result == Phone::PhoneUdp::Result::Media)
                    return true;
                if (Result != Phone::PhoneUdp::Result::Again)
                    return false;
            }
            while (Clock::now() < Deadline);
            return false;
        }

        auto Frame(unsigned Id, bool KeyFrame, unsigned Skip, bool Corrupt = false) -> void
        {
            Bytes Body(2900, static_cast<std::uint8_t>(Id));
            Body[0] = KeyFrame ? 2 : 0;
            auto Cipher = Phone::EncryptGcmFrame(Key, Id, Phone::MsgVideoFrame, Body);
            if (Corrupt)
                Cipher[100] ^= 1;
            Bytes Parity(1200);
            for (size_t I = 0; I < Cipher.size(); ++I)
                Parity[I % 1200] ^= Cipher[I];
            for (unsigned Index : {2u, 0u, 0u, 1u, 0x8000u})
            {
                const bool Checksum = Index == 0x8000u;
                if (!Checksum && (Skip & (1u << Index)))
                    continue;
                Bytes Wire(16);
                const unsigned Header[]{htonl(0x4c525501), htonl(Id),
                    htonl(static_cast<unsigned>(Cipher.size())), htonl(Index << 16)};
                std::memcpy(Wire.data(), Header, 16);
                if (Checksum)
                    Wire.insert(Wire.end(), Parity.begin(), Parity.end());
                else
                {
                    const auto Offset = Index * 1200;
                    Wire.insert(Wire.end(), Cipher.begin() + Offset,
                        Cipher.begin() + std::min<size_t>(Offset + 1200, Cipher.size()));
                }
                const int Size = static_cast<int>(Wire.size());
                Check(send(Source, reinterpret_cast<const char*>(Wire.data()), Size, 0) == Size, "send");
            }
        }

        auto Exercise() -> void
        {
            Setup(false);
            Frame(1, true, 2);
            Check(Wait(200) && Plain.size() == 2901 && Plain.back() == 1 && Udp.Repairs() == 1, "XOR");
            Frame(3, false, 0);
            Frame(2, false, 0);
            Check(Wait(200) && Plain.back() == 2 && Wait(200) && Plain.back() == 3, "frame order");
            Frame(4, false, 3);
            Frame(5, false, 0);
            Check(!Wait(300) && Signal == 4 && Udp.Losses() == 1, "lost reference");
            Frame(6, true, 0, true);
            Check(!Wait(40), "integrity");
            Frame(7, true, 4);
            Check(Wait(200) && Plain.back() == 7, "sync recovery");
            Check(!Wait(3000) && Signal == 1 && !Udp.Active(), "silent channel fallback");
            std::puts("PASS XOR, tail, duplicates, ordering, loss, sync recovery, timeout");
        }

        auto Java(unsigned Port) -> void
        {
            auto Address = Local(Port);
            Check(connect(Direct, reinterpret_cast<sockaddr*>(&Address), sizeof(Address)) == 0,
                "JVM connect");
            Bytes Offer(67);
            Check(recv(Direct, reinterpret_cast<char*>(Offer.data()), 67, MSG_WAITALL) == 67, "JVM offer");
            Udp.Control(Direct, Offer);
            Check(!Wait(80) && Signal == 3, "JVM probe");
            Udp.Control(Direct, Bytes{2});
            Check(send(Direct, "2", 1, 0) == 1, "JVM confirm");
            Check(Wait(500) && Plain.size() == 100069 && Plain.front() == Phone::MsgVideoBundle &&
                    Plain.back() == 42,
                "JVM sync");
            Check(Wait(500) && Plain.front() == Phone::MsgAudioFrame && Plain.size() == 1924, "JVM audio");
            for (int I = 0; I < 144; ++I)
            {
                Check(Wait(500) && Plain.size() == 35001 && Plain.front() == Phone::MsgVideoFrame &&
                        Plain.back() == I,
                    "JVM video");
            }
            Check(send(Direct, "0", 1, 0) == 1, "JVM finish");
            std::puts("PASS Java -> C++ 100KB sync, audio, 144 x 35KB video");
        }
    };
} // namespace

int main(int Count, char** Args)
{
    WSADATA Data{};
    if (WSAStartup(MAKEWORD(2, 2), &Data))
        return 2;
    int Code = 0;
    try
    {
        Fixture Test;
        if (Count == 2)
            Test.Java(static_cast<unsigned>(std::stoul(Args[1])));
        else
        {
            Test.Exercise();
            Fixture Blocked;
            Blocked.Setup(true);
            Check(!Blocked.Wait(1900) && Blocked.Signal == 1 && !Blocked.Udp.Active(), "probe fallback");
            std::puts("PASS blocked UDP stays on TCP");
        }
    }
    catch (const std::exception& Error)
    {
        std::fprintf(stderr, "FAIL %s\n", Error.what());
        Code = 1;
    }
    WSACleanup();
    return Code;
}
