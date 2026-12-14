#pragma once

/** @file
 * @brief 直连 UDP 输入快通道（FastInputReceiver / FastInputSender）共享帧编解码、SipHash 校验与主机光标查询辅助。
 */

#include <LanRemote/Core/Detail/WireCodec.hpp>
#include <LanRemote/Core/DirectTransport.hpp>
#include <LanRemote/Core/Input.hpp>

#include <boost/asio/ip/udp.hpp>
#include <boost/asio/socket_base.hpp>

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
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

namespace lr::media::detail
{
    // 32 字节极速输入帧：
    // [0..1]   Magic "FI"
    // [2]      Kind: 1=Input(运动), 2=Ping, 3=Pong(+光标), 4=Cursor, 5=ReliableInput(离散), 6=ReliableAck(+光标)
    // [3]      Version (1)
    // [4..7]   Seq (u32 BE)
    // [8..11]  TimestampUs (u32 BE)
    // [12..13] DisplayId (u16 BE)
    // [14..23] Payload (10B): [14..18]=主输入包, [19..23]=可选前置绝对Move; 或 [14]=CursorShapeId, [15]=1
    // [24..31] SipHash-1-3 MAC (8B over bytes [0..23])
    inline constexpr std::size_t FastPacketSize = 32;
    inline constexpr std::uint8_t FastMagic0 = 'F';
    inline constexpr std::uint8_t FastMagic1 = 'I';
    inline constexpr std::uint8_t FastKindInput = 1;
    inline constexpr std::uint8_t FastKindPing = 2;
    inline constexpr std::uint8_t FastKindPong = 3;
    inline constexpr std::uint8_t FastKindCursor = 4;
    inline constexpr std::uint8_t FastKindReliableInput = 5;
    inline constexpr std::uint8_t FastKindReliableAck = 6;
    inline constexpr std::uint8_t FastVersion = 1;

    inline auto ApplyLowLatencyUdpOptions(boost::asio::ip::udp::socket& Socket) noexcept
        -> void
    {
        boost::system::error_code Ec;
        Socket.non_blocking(true, Ec);
        Socket.set_option(boost::asio::socket_base::send_buffer_size(256 * 1024), Ec);
        Socket.set_option(boost::asio::socket_base::receive_buffer_size(256 * 1024), Ec);
        const auto Native = Socket.native_handle();
        const int Tos = 0xB8; // DSCP EF (46) 最高优先级无线/交换机队列
        (void)::setsockopt(Native, IPPROTO_IP, IP_TOS, reinterpret_cast<const char*>(&Tos), sizeof(Tos));
#ifdef _WIN32
        BOOL ConnReset = FALSE;
        DWORD BytesReturned = 0;
        constexpr DWORD SioUdpConnReset = 0x9800000Cu;
        (void)::WSAIoctl(Native, SioUdpConnReset, &ConnReset, sizeof(ConnReset),
            nullptr, 0, &BytesReturned, nullptr, nullptr);
#endif
    }

    [[nodiscard]] inline auto PackEndpoint(const boost::asio::ip::udp::endpoint& Ep) noexcept
        -> std::uint64_t
    {
        const auto IpHost = Ep.address().is_v4() ? Ep.address().to_v4().to_uint() : 0u;
        const auto PortHost = Ep.port();
        return (std::uint64_t{IpHost} << 16) | std::uint64_t{PortHost};
    }

    [[nodiscard]] inline auto NowLow32Us(std::chrono::steady_clock::time_point Origin) noexcept
        -> std::uint32_t
    {
        return static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - Origin)
                .count());
    }

    [[nodiscard]] inline auto BuildFastPacket(std::uint8_t Kind, std::uint32_t Seq,
        std::uint32_t TimestampUs, std::uint16_t DisplayId, std::span<const std::uint8_t> Payload,
        std::uint64_t Key0, std::uint64_t Key1) noexcept
        -> std::array<std::uint8_t, FastPacketSize>
    {
        std::array<std::uint8_t, FastPacketSize> Buf{};
        Buf[0] = FastMagic0;
        Buf[1] = FastMagic1;
        Buf[2] = Kind;
        Buf[3] = FastVersion;
        lr::detail::WriteBe32(Buf.data() + 4, Seq);
        lr::detail::WriteBe32(Buf.data() + 8, TimestampUs);
        lr::detail::WriteBe16(Buf.data() + 12, DisplayId);
        const std::size_t CopyLen = std::min<std::size_t>(Payload.size(), 10u);
        std::copy_n(Payload.begin(), CopyLen, Buf.begin() + 14);
        const std::uint64_t Mac = SipHash13(Key0, Key1, std::span<const std::uint8_t>(Buf.data(), 24));
        lr::detail::WriteBe64(Buf.data() + 24, Mac);
        return Buf;
    }

    [[nodiscard]] inline auto VerifyFastPacket(std::span<const std::uint8_t> Data, std::uint64_t Key0,
        std::uint64_t Key1) noexcept
        -> bool
    {
        if (Data.size() != FastPacketSize || Data[0] != FastMagic0 || Data[1] != FastMagic1 ||
            Data[3] != FastVersion)
        {
            return false;
        }
        const std::uint64_t Expected = SipHash13(Key0, Key1, Data.subspan(0, 24));
        return Expected == lr::detail::ReadBe64(Data.data() + 24);
    }

    [[nodiscard]] inline auto CheckReplayWindow(std::uint32_t Seq, std::uint32_t& Highest,
        std::uint64_t& Mask) noexcept
        -> bool
    {
        if (Seq == 0)
        {
            return true;
        }
        if (Seq > Highest)
        {
            const std::uint32_t Shift = Seq - Highest;
            Mask = Shift >= 64 ? 1ull : ((Mask << Shift) | 1ull);
            Highest = Seq;
            return true;
        }
        const std::uint32_t Diff = Highest - Seq;
        if (Diff >= 64 || ((Mask >> Diff) & 1ull) != 0)
        {
            return false;
        }
        Mask |= (1ull << Diff);
        return true;
    }

    [[nodiscard]] inline auto QueryHostCursorShape() noexcept
        -> CursorShapeId
    {
#ifdef _WIN32
        struct DesktopSync
        {
            HDESK Owned = nullptr;
            std::chrono::steady_clock::time_point NextCheck{};

            ~DesktopSync()
            {
                if (Owned)
                {
                    CloseDesktop(Owned);
                }
            }

            void Sync(bool Force) noexcept
            {
                const auto Now = std::chrono::steady_clock::now();
                if (!Force && Now < NextCheck)
                {
                    return;
                }
                NextCheck = Now + std::chrono::milliseconds(200);
                HDESK Desk = OpenInputDesktop(0, FALSE, GENERIC_ALL);
                if (!Desk)
                {
                    Desk = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS | DESKTOP_SWITCHDESKTOP);
                }
                if (!Desk)
                {
                    return;
                }
                wchar_t InName[64]{};
                wchar_t CurName[64]{};
                HDESK Cur = GetThreadDesktop(GetCurrentThreadId());
                if (GetUserObjectInformationW(Desk, UOI_NAME, InName, sizeof(InName), nullptr) &&
                    Cur &&
                    GetUserObjectInformationW(Cur, UOI_NAME, CurName, sizeof(CurName), nullptr) &&
                    _wcsicmp(InName, CurName) == 0)
                {
                    CloseDesktop(Desk);
                    return;
                }
                if (SetThreadDesktop(Desk))
                {
                    if (Owned && Owned != Desk)
                    {
                        CloseDesktop(Owned);
                    }
                    Owned = Desk;
                }
                else
                {
                    CloseDesktop(Desk);
                }
            }
        };
        thread_local DesktopSync DeskSync;
        DeskSync.Sync(false);
        CURSORINFO Info{};
        Info.cbSize = sizeof(Info);
        if (!GetCursorInfo(&Info))
        {
            DeskSync.Sync(true);
            if (!GetCursorInfo(&Info))
            {
                return CursorShapeId::Arrow;
            }
        }
        if ((Info.flags & CURSOR_SHOWING) == 0)
        {
            return CursorShapeId::Hidden;
        }
        static const std::array<std::pair<HCURSOR, CursorShapeId>, 14> Table{{
            {LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)), CursorShapeId::Arrow},
            {LoadCursorW(nullptr, MAKEINTRESOURCEW(32513)), CursorShapeId::IBeam},
            {LoadCursorW(nullptr, MAKEINTRESOURCEW(32514)), CursorShapeId::Wait},
            {LoadCursorW(nullptr, MAKEINTRESOURCEW(32515)), CursorShapeId::Cross},
            {LoadCursorW(nullptr, MAKEINTRESOURCEW(32642)), CursorShapeId::SizeNwSe},
            {LoadCursorW(nullptr, MAKEINTRESOURCEW(32643)), CursorShapeId::SizeNeSw},
            {LoadCursorW(nullptr, MAKEINTRESOURCEW(32644)), CursorShapeId::SizeWe},
            {LoadCursorW(nullptr, MAKEINTRESOURCEW(32645)), CursorShapeId::SizeNs},
            {LoadCursorW(nullptr, MAKEINTRESOURCEW(32646)), CursorShapeId::SizeAll},
            {LoadCursorW(nullptr, MAKEINTRESOURCEW(32648)), CursorShapeId::No},
            {LoadCursorW(nullptr, MAKEINTRESOURCEW(32649)), CursorShapeId::Hand},
            {LoadCursorW(nullptr, MAKEINTRESOURCEW(32650)), CursorShapeId::AppStarting},
            {LoadCursorW(nullptr, MAKEINTRESOURCEW(32651)), CursorShapeId::Help},
            {LoadCursorW(nullptr, MAKEINTRESOURCEW(32516)), CursorShapeId::UpArrow},
        }};
        for (const auto& [Handle, Shape] : Table)
        {
            if (Handle && Info.hCursor == Handle)
            {
                return Shape;
            }
        }
#endif
        return CursorShapeId::Arrow;
    }
} // namespace lr::media::detail
