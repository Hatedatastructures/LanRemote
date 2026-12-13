#include <LanRemote/Media/MobileDirectHost.hpp>
#include <LanRemote/Media/Endpoint.hpp>
#include <LanRemote/Core/AsyncRuntime.hpp>
#include <LanRemote/Core/DirectTransport.hpp>
#include <LanRemote/Core/Fec.hpp>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>

#ifdef _WIN32
#include "HdrCapture.hpp"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include <windows.h>
#include <audioclient.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <timeapi.h>
#include <wrl/client.h>
#endif

#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <gst/video/video-event.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace lr::media
{
    namespace
    {
        constexpr std::size_t KeySize = 32;
        constexpr std::size_t NonceSize = 12;
        constexpr std::size_t TagSize = 16;
        constexpr std::uint32_t MaxFrameBytes = 8u * 1024u * 1024u;
        constexpr std::uint32_t HostToClientDir = 0x4C524843u; // "LRHC"
        constexpr std::uint32_t ClientToHostDir = 0x4C524348u; // "LRCH"
        constexpr std::uint8_t MsgVideoAu = 0x01u;
        constexpr std::uint8_t MsgInput = 0x02u;
        constexpr std::uint8_t MsgRequestKeyframe = 0x03u;
        constexpr std::uint8_t MsgAudioPcm = 0x04u;
        constexpr std::uint8_t MsgPing = 0x05u;
        constexpr std::uint8_t MsgAudioToggle = 0x06u;
        constexpr std::uint8_t MsgSetBitrate = 0x07u;
        constexpr std::uint8_t MsgDisplayChanged = 0x08u;
        constexpr std::uint8_t MsgAudioAdpcm = 0x09u;
        constexpr std::uint8_t MsgVoiceUplink = 0x0Au;
        constexpr std::uint8_t MsgUdpNack = 0x0Bu;
        constexpr std::uint8_t MsgUdpFeedback = 0x0Cu;
        constexpr std::uint8_t MsgUdpHello = 0x0Du;

        // UDP + AVX2 RS-FEC 分片包头（28 字节）：
        // [0..1] "LU" | [2] Kind(1=VideoShard,2=AudioAdpcm,3=Pong,4=DisplayChanged) | [3] Flags(bit0=Key,bit1=Parity)
        // [4..7] FrameId | [8] ShardIdx | [9] DataShards | [10] ParityShards | [11] Reserved
        // [12..15] CipherFrameBytes | [16..19] TimestampUs | [20..27] SipHash-1-3(20B header + payload)
        constexpr std::size_t UdpShardHeaderSize = 28u;
        constexpr std::size_t UdpMaxShardPayload = 1320u;
        constexpr std::uint8_t UdpKindVideoShard = 1u;
        constexpr std::uint8_t UdpKindAudioAdpcm = 2u;
        constexpr std::uint8_t UdpKindPong = 3u;
        constexpr std::uint8_t UdpKindDisplayChanged = 4u;
        constexpr std::uint8_t UdpKindClientHello = 0x10u;
        constexpr std::uint8_t UdpKindClientInput = 0x11u;
        constexpr std::uint8_t UdpKindClientNack = 0x12u;
        constexpr std::uint8_t UdpKindClientFeedback = 0x13u;
        constexpr std::uint8_t UdpKindClientPing = 0x14u;
        constexpr std::uint8_t UdpKindClientVoice = 0x15u;
        constexpr std::uint8_t UdpKindClientKeyframe = 0x16u;
        constexpr std::size_t UdpNackHistoryFrames = 10u;
        constexpr unsigned AudioTargetRate = 48000u;
        constexpr std::size_t AudioChunkFrames = 480u; // 10ms @ 48kHz stereo: PCM 1920B -> IMA-ADPCM 485B (4x 压缩)

        constexpr std::array<int, 16> ImaIndexTable{-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};
        constexpr std::array<int, 89> ImaStepTable{
            7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66,
            73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449,
            494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272,
            2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
            11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};

        struct ImaChannel
        {
            int Predictor = 0;
            int Index = 0;

            std::uint8_t EncodeSample(int Sample) noexcept
            {
                const int Step = ImaStepTable[static_cast<std::size_t>(Index)];
                int Diff = Sample - Predictor;
                std::uint8_t Code = 0;
                if (Diff < 0)
                {
                    Code = 8;
                    Diff = -Diff;
                }
                int Delta = Step >> 3;
                if (Diff >= Step)
                {
                    Code |= 4;
                    Diff -= Step;
                    Delta += Step;
                }
                if (Diff >= (Step >> 1))
                {
                    Code |= 2;
                    Diff -= (Step >> 1);
                    Delta += (Step >> 1);
                }
                if (Diff >= (Step >> 2))
                {
                    Code |= 1;
                    Delta += (Step >> 2);
                }
                Predictor = std::clamp(Predictor + ((Code & 8) ? -Delta : Delta), -32768, 32767);
                Index = std::clamp(Index + ImaIndexTable[Code], 0, 88);
                return Code;
            }
        };

        void EncodeStereoImaBlock(const std::int16_t* Interleaved, std::size_t Frames,
            ImaChannel& Left, ImaChannel& Right, std::vector<std::uint8_t>& Out)
        {
            Out.resize(6 + (Frames > 1 ? Frames - 1 : 0));
            Left.Predictor = Interleaved[0];
            Right.Predictor = Interleaved[1];
            Out[0] = static_cast<std::uint8_t>(Left.Predictor & 0xFF);
            Out[1] = static_cast<std::uint8_t>((Left.Predictor >> 8) & 0xFF);
            Out[2] = static_cast<std::uint8_t>(Left.Index);
            Out[3] = static_cast<std::uint8_t>(Right.Predictor & 0xFF);
            Out[4] = static_cast<std::uint8_t>((Right.Predictor >> 8) & 0xFF);
            Out[5] = static_cast<std::uint8_t>(Right.Index);
            for (std::size_t F = 1; F < Frames; ++F)
            {
                const std::uint8_t CodeL = Left.EncodeSample(Interleaved[F * 2u]);
                const std::uint8_t CodeR = Right.EncodeSample(Interleaved[F * 2u + 1u]);
                Out[5 + F] = static_cast<std::uint8_t>((CodeL & 0x0Fu) | ((CodeR & 0x0Fu) << 4));
            }
        }

        template <class T>
        auto GstOwned(T* Ptr)
        {
            return std::unique_ptr<T, void (*)(T*)>(Ptr, [](T* P) { gst_object_unref(P); });
        }

        auto HasElementFactory(const char* Name) -> bool
        {
            return static_cast<bool>(GstOwned(gst_element_factory_find(Name)));
        }

        auto Base64Encode(std::span<const std::uint8_t> Data) -> std::string
        {
            std::string Out(((Data.size() + 2) / 3) * 4, '\0');
            const int Written = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(Out.data()), Data.data(),
                static_cast<int>(Data.size()));
            if (Written < 0)
                throw std::runtime_error("base64 encode failed");
            Out.resize(static_cast<std::size_t>(Written));
            return Out;
        }

        auto MakeNonce(std::uint32_t Dir, std::uint64_t Counter) noexcept -> std::array<std::uint8_t, NonceSize>
        {
            std::array<std::uint8_t, NonceSize> Nonce{};
            Nonce[0] = static_cast<std::uint8_t>(Dir >> 24);
            Nonce[1] = static_cast<std::uint8_t>((Dir >> 16) & 0xFFu);
            Nonce[2] = static_cast<std::uint8_t>((Dir >> 8) & 0xFFu);
            Nonce[3] = static_cast<std::uint8_t>(Dir & 0xFFu);
            for (std::size_t I = 0; I < 8; ++I)
                Nonce[4 + I] = static_cast<std::uint8_t>((Counter >> (56 - I * 8)) & 0xFFu);
            return Nonce;
        }

        void WriteU32Be(std::uint8_t* Dst, std::uint32_t Val) noexcept
        {
            Dst[0] = static_cast<std::uint8_t>(Val >> 24);
            Dst[1] = static_cast<std::uint8_t>((Val >> 16) & 0xFFu);
            Dst[2] = static_cast<std::uint8_t>((Val >> 8) & 0xFFu);
            Dst[3] = static_cast<std::uint8_t>(Val & 0xFFu);
        }

        void WriteU64Be(std::uint8_t* Dst, std::uint64_t Val) noexcept
        {
            for (std::size_t I = 0; I < 8; ++I)
                Dst[I] = static_cast<std::uint8_t>((Val >> (56 - I * 8)) & 0xFFu);
        }

        auto ReadU32Be(const std::uint8_t* Src) noexcept -> std::uint32_t
        {
            return (std::uint32_t{Src[0]} << 24) | (std::uint32_t{Src[1]} << 16) |
                (std::uint32_t{Src[2]} << 8) | std::uint32_t{Src[3]};
        }

        auto ComputeNvencVbvKbits(unsigned Kbps, unsigned Fps) noexcept -> unsigned
        {
            // 单帧紧致 VBV（上限 20000 kbits 完整覆盖 500 Mbps @ 30/60/120/144fps 无码率瓶颈）
            const unsigned ClampedFps = std::clamp(Fps, 30u, 144u);
            return std::clamp(Kbps / ClampedFps, 128u, 20000u);
        }

        auto ComputeDirectSendBufferBytes(unsigned Kbps) noexcept -> int
        {
            if (Kbps > 250000u)
                return 1024 * 1024;
            if (Kbps > 100000u)
                return 512 * 1024;
            return 128 * 1024;
        }

#ifdef _WIN32
        struct ScopedDirectThreadPriority
        {
            HANDLE MmcssHandle = nullptr;
            explicit ScopedDirectThreadPriority(const wchar_t* TaskName = L"Games") noexcept
            {
                using SetMmThreadFn = HANDLE(WINAPI*)(LPCWSTR, LPDWORD);
                static const auto SetMmThread = []() -> SetMmThreadFn
                {
                    if (const auto Mod = LoadLibraryW(L"avrt.dll"))
                        return reinterpret_cast<SetMmThreadFn>(
                            GetProcAddress(Mod, "AvSetMmThreadCharacteristicsW"));
                    return nullptr;
                }();
                if (SetMmThread)
                {
                    DWORD TaskIndex = 0;
                    MmcssHandle = SetMmThread(TaskName, &TaskIndex);
                }
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
            }
            ~ScopedDirectThreadPriority() noexcept
            {
                if (!MmcssHandle)
                    return;
                using RevertFn = BOOL(WINAPI*)(HANDLE);
                static const auto Revert = []() -> RevertFn
                {
                    if (const auto Mod = LoadLibraryW(L"avrt.dll"))
                        return reinterpret_cast<RevertFn>(
                            GetProcAddress(Mod, "AvRevertMmThreadCharacteristics"));
                    return nullptr;
                }();
                if (Revert)
                    Revert(MmcssHandle);
            }
        };

        auto SendAll(SOCKET Sock, const std::uint8_t* Data, std::size_t Len) -> bool
        {
            std::size_t Sent = 0;
            while (Sent < Len)
            {
                const int Chunk = static_cast<int>(std::min<std::size_t>(Len - Sent, 512 * 1024));
                const int Rc = send(Sock, reinterpret_cast<const char*>(Data + Sent), Chunk, 0);
                if (Rc <= 0)
                    return false;
                Sent += static_cast<std::size_t>(Rc);
            }
            return true;
        }

        auto RecvAll(SOCKET Sock, std::uint8_t* Data, std::size_t Len) -> bool
        {
            std::size_t Got = 0;
            while (Got < Len)
            {
                const int Chunk = static_cast<int>(std::min<std::size_t>(Len - Got, 256 * 1024));
                const int Rc = recv(Sock, reinterpret_cast<char*>(Data + Got), Chunk, 0);
                if (Rc <= 0)
                    return false;
                Got += static_cast<std::size_t>(Rc);
            }
            return true;
        }

        auto FloatToS16(float Sample) noexcept -> std::int16_t
        {
            const float Clamped = std::clamp(Sample, -1.0f, 1.0f);
            return static_cast<std::int16_t>(std::lrintf(Clamped * 32767.0f));
        }

        struct AudioResampleState
        {
            double Phase = 0.0;
            std::int16_t PrevL = 0;
            std::int16_t PrevR = 0;
            bool HasPrev = false;
            UINT32 LastSrcRate = 0;
        };

        void AppendStereoS16(const BYTE* Data, UINT32 NumFrames, DWORD Flags, const WAVEFORMATEX* Format,
            AudioResampleState& Resample, std::vector<std::int16_t>& OutStereo48k)
        {
            if (!NumFrames || !Format || Format->nChannels == 0 || Format->nSamplesPerSec == 0)
                return;
            const unsigned SrcRate = Format->nSamplesPerSec;
            const unsigned Channels = Format->nChannels;
            if (Resample.LastSrcRate != SrcRate)
            {
                Resample = {};
                Resample.LastSrcRate = SrcRate;
            }
            bool IsFloat = (Format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);
            bool IsPcm16 = (Format->wFormatTag == WAVE_FORMAT_PCM && Format->wBitsPerSample == 16);
            if (Format->wFormatTag == WAVE_FORMAT_EXTENSIBLE && Format->cbSize >= 22)
            {
                const auto* Ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(Format);
                IsFloat = (Ext->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT && Format->wBitsPerSample == 32);
                IsPcm16 = (Ext->SubFormat == KSDATAFORMAT_SUBTYPE_PCM && Format->wBitsPerSample == 16);
            }
            if (!IsFloat && !IsPcm16)
                return;

            const auto ReadStereo = [&](UINT32 FrameIdx) -> std::pair<std::int16_t, std::int16_t>
            {
                if ((Flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || !Data)
                    return {0, 0};
                if (IsFloat)
                {
                    const auto* F = reinterpret_cast<const float*>(Data) + static_cast<std::size_t>(FrameIdx) * Channels;
                    float L = F[0];
                    float R = Channels > 1 ? F[1] : L;
                    if (Channels >= 6)
                    {
                        const float Center = F[2] * 0.7071f;
                        const float SurL = F[4] * 0.5f + (Channels >= 8 ? F[6] * 0.5f : 0.0f);
                        const float SurR = F[5] * 0.5f + (Channels >= 8 ? F[7] * 0.5f : 0.0f);
                        L = std::clamp(L + Center + SurL, -1.0f, 1.0f);
                        R = std::clamp(R + Center + SurR, -1.0f, 1.0f);
                    }
                    return {FloatToS16(L), FloatToS16(R)};
                }
                const auto* S = reinterpret_cast<const std::int16_t*>(Data) + static_cast<std::size_t>(FrameIdx) * Channels;
                const std::int16_t L = S[0];
                const std::int16_t R = Channels > 1 ? S[1] : L;
                return {L, R};
            };

            if (SrcRate == AudioTargetRate)
            {
                const std::size_t Base = OutStereo48k.size();
                OutStereo48k.resize(Base + static_cast<std::size_t>(NumFrames) * 2u);
                for (UINT32 I = 0; I < NumFrames; ++I)
                {
                    const auto [L, R] = ReadStereo(I);
                    OutStereo48k[Base + I * 2u] = L;
                    OutStereo48k[Base + I * 2u + 1u] = R;
                }
                const auto [LastL, LastR] = ReadStereo(NumFrames - 1u);
                Resample.PrevL = LastL;
                Resample.PrevR = LastR;
                Resample.HasPrev = true;
                return;
            }

            // 跨包连续相位线性重采样至 48kHz（消除 44.1kHz / 96kHz 声卡在包边界处的周期性咔嗒声）
            const double Step = static_cast<double>(SrcRate) / static_cast<double>(AudioTargetRate);
            double Pos = Resample.Phase;
            while (Pos < static_cast<double>(NumFrames))
            {
                std::int16_t L0 = 0, R0 = 0, L1 = 0, R1 = 0;
                double Frac = 0.0;
                if (Pos < 0.0)
                {
                    const auto First = ReadStereo(0);
                    L0 = Resample.HasPrev ? Resample.PrevL : First.first;
                    R0 = Resample.HasPrev ? Resample.PrevR : First.second;
                    L1 = First.first;
                    R1 = First.second;
                    Frac = Pos + 1.0;
                }
                else
                {
                    const auto Idx0 = std::min<UINT32>(static_cast<UINT32>(Pos), NumFrames - 1u);
                    const auto Idx1 = std::min<UINT32>(Idx0 + 1u, NumFrames - 1u);
                    Frac = Pos - static_cast<double>(Idx0);
                    const auto [A0, B0] = ReadStereo(Idx0);
                    const auto [A1, B1] = ReadStereo(Idx1);
                    L0 = A0;
                    R0 = B0;
                    L1 = A1;
                    R1 = B1;
                }
                OutStereo48k.push_back(static_cast<std::int16_t>(std::lrint(L0 + (L1 - L0) * Frac)));
                OutStereo48k.push_back(static_cast<std::int16_t>(std::lrint(R0 + (R1 - R0) * Frac)));
                Pos += Step;
            }
            Resample.Phase = Pos - static_cast<double>(NumFrames);
            const auto [LastL, LastR] = ReadStereo(NumFrames - 1u);
            Resample.PrevL = LastL;
            Resample.PrevR = LastR;
            Resample.HasPrev = true;
        }
#endif
    } // namespace

    struct MobileDirectHost::Impl : std::enable_shared_from_this<Impl>
    {
        explicit Impl(MobileDirectOptions Config)
            : Options_(std::move(Config)), AudioEnabled_(Options_.ShareAudio)
        {
            Initialize({});
            if (RAND_bytes(Key_.data(), static_cast<int>(Key_.size())) != 1)
                throw std::runtime_error("cannot generate direct stream key");
            KeyB64_ = Base64Encode(Key_);

#ifdef _WIN32
            ListenSock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (ListenSock_ == INVALID_SOCKET)
                throw std::runtime_error("cannot create direct stream listening socket");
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
            std::memcpy(&SipKey0_, Key_.data(), 8);
            std::memcpy(&SipKey1_, Key_.data() + 8, 8);

            try
            {
                timeBeginPeriod(1);
                HighResTimerActive_ = true;
                // 远控会话启动时唤醒可能处于熄屏节能状态的被控端显示器，避免 DXGI 采集不到任何帧
                SetThreadExecutionState(ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
                INPUT WakeInput{};
                WakeInput.type = INPUT_MOUSE;
                WakeInput.mi.dwFlags = MOUSEEVENTF_MOVE;
                SendInput(1, &WakeInput, sizeof(WakeInput));
                // 虚拟屏切换拓扑后给 DWM 150ms 稳定期，避免刚建屏时 DXGI 抓到空/黑交换链
                if (Options_.Video.VirtualDisplay)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(150));
                }
                // 优先采用原生零拷贝 DXGI 脏矩形局部动态渲染（NativeCapture / WgcCapture 内部优先 DXGI Duplication，
                // 仅拷贝脏矩形并在 DWM Present 微秒级唤醒），异常或安全桌面自动无缝回退 GStreamer DXGI / H.264。
                const std::array<std::pair<bool, bool>, 4> Attempts{{
                    {true, Options_.PreferHevc},
                    {false, Options_.PreferHevc},
                    {true, false},
                    {false, false},
                }};
                std::exception_ptr LastError;
                bool Started = false;
                for (std::size_t I = 0; I < Attempts.size(); ++I)
                {
                    const auto [UseWgc, AllowHevc] = Attempts[I];
                    if (I > 0 && Attempts[I] == Attempts[I - 1])
                        continue;
                    try
                    {
                        TeardownPipeline();
                        BuildPipeline(UseWgc, AllowHevc);
                        Started = true;
                        break;
                    }
                    catch (...)
                    {
                        LastError = std::current_exception();
                    }
                }
                if (!Started)
                {
                    if (LastError)
                        std::rethrow_exception(LastError);
                    throw std::runtime_error("cannot start direct stream pipeline");
                }
            }
            catch (...)
            {
                Close();
                throw;
            }
#else
            throw std::runtime_error("MobileDirectHost is only supported on Windows");
#endif
        }

        void Start()
        {
#ifdef _WIN32
            InitUdpEngine();
            Worker_ = std::thread([this] { RunWorker(); });
#endif
        }

        ~Impl()
        {
            Close();
        }

        void TeardownPipeline()
        {
            if (NativeCapture_)
                NativeCapture_->Stop();
            if (Pipeline_)
                gst_element_set_state(Pipeline_, GST_STATE_NULL);
            NativeCapture_.reset();
            if (Encoder_)
            {
                gst_object_unref(Encoder_);
                Encoder_ = nullptr;
            }
            if (Sink_)
            {
                gst_object_unref(Sink_);
                Sink_ = nullptr;
            }
            if (Pipeline_)
            {
                gst_object_unref(Pipeline_);
                Pipeline_ = nullptr;
            }
        }

        void BuildPipeline(bool UseWgc, bool AllowHevc)
        {
#ifdef _WIN32
            const bool HasNvencHevc =
                AllowHevc && !Options_.Video.Software && HasElementFactory("nvd3d11h265enc");
            const bool HasNvencAvc =
                !HasNvencHevc && !Options_.Video.Software && HasElementFactory("nvd3d11h264enc");
            const bool HasMf =
                !HasNvencHevc && !HasNvencAvc && !Options_.Video.Software && HasElementFactory("mfh264enc");
            const auto W = Options_.Video.MaxWidth;
            const auto H = Options_.Video.MaxHeight;
            const auto Fps = Options_.Video.Fps;
            const auto Kbps = std::clamp(Options_.Video.Kbps, 1000u, 500000u);
            TargetBitrateKbps_.store(Kbps, std::memory_order_relaxed);
            CurrentBitrateKbps_.store(Kbps, std::memory_order_relaxed);
            UsesNvenc_ = HasNvencHevc || HasNvencAvc;
            // 仅 WGC scRGB 管线执行 PQ 转换；DXGI 回退路径绝不将 8-bit BGRA 误标为 bt2100-pq（避免严重过曝）
            const bool Hdr10 = UseWgc && HasNvencHevc && Options_.Video.Color == VideoColor::Hdr10;
            ActiveHdr10_ = Hdr10;
            const std::string CaptureTag = UseWgc ? "WGC Direct" : "DXGI Direct";

            // 单帧零积压硬件管线：DXGI/WGC -> d3d11convert -> queue(max=1) -> NVENC(无 parser 缓冲) -> appsink(max=1)
            std::string Desc;
            if (UseWgc)
            {
                Desc = "appsrc name=capture is-live=true do-timestamp=true format=time max-buffers=1 max-bytes=0 "
                       "leaky-type=downstream ! ";
            }
            else
            {
                Desc = "d3d11screencapturesrc name=capture show-cursor=true";
                if (Options_.Monitor != 0)
                    Desc += " monitor-handle=" + std::to_string(Options_.Monitor);
                Desc += " ! video/x-raw(memory:D3D11Memory),format=BGRA,framerate=" + std::to_string(Fps) +
                    "/1 ! ";
            }
            Desc += std::string("d3d11convert gamma-mode=none primaries-mode=none ! video/x-raw(memory:D3D11Memory),format=") +
                (Hdr10 ? "P010_10LE,colorimetry=bt2100-pq,width=" : "NV12,colorimetry=bt709,width=") +
                std::to_string(W) + ",height=" + std::to_string(H) + ",framerate=" + std::to_string(Fps) +
                "/1,pixel-aspect-ratio=1/1 ! queue max-size-buffers=1 max-size-bytes=0 max-size-time=0 "
                "leaky=downstream ! ";

            if (HasNvencHevc)
            {
                const unsigned VbvKbits = ComputeNvencVbvKbits(Kbps, Fps);
                // 限顶低延迟 VBR（rc-mode=vbr + max-bitrate）：静止/常规画面仅发 1~10 KB（<0.2ms 空口），
                // 彻底消除 CBR 恒定填充撑爆 Wi-Fi 队列导致的 10~30ms 延迟膨胀，局域网延迟直压至物理下限。
                Desc += "nvd3d11h265enc name=encoder preset=p1 tune=ultra-low-latency rc-mode=vbr "
                        "multi-pass=disabled spatial-aq=false temporal-aq=false strict-gop=true "
                        "zerolatency=true bframes=0 gop-size=-1 repeat-sequence-header=true aud=false bitrate=" +
                    std::to_string(Kbps) + " max-bitrate=" + std::to_string(Kbps) +
                    " vbv-buffer-size=" + std::to_string(VbvKbits) +
                    (Hdr10 ? " ! video/x-h265,stream-format=byte-stream,alignment=au,profile=main-10 ! "
                           : " ! video/x-h265,stream-format=byte-stream,alignment=au ! ");
                Codec_ = "h265";
                Backend_ = CaptureTag + (Hdr10 ? " / NVENC H.265 10-bit HDR" : " / NVENC H.265");
            }
            else if (HasNvencAvc)
            {
                const unsigned VbvKbits = ComputeNvencVbvKbits(Kbps, Fps);
                Desc += "nvd3d11h264enc name=encoder preset=p1 tune=ultra-low-latency rc-mode=vbr "
                        "multi-pass=disabled spatial-aq=false temporal-aq=false strict-gop=true "
                        "zerolatency=true bframes=0 gop-size=-1 repeat-sequence-header=true aud=false bitrate=" +
                    std::to_string(Kbps) + " max-bitrate=" + std::to_string(Kbps) +
                    " vbv-buffer-size=" + std::to_string(VbvKbits) +
                    " ! video/x-h264,stream-format=byte-stream,alignment=au ! ";
                Codec_ = "h264";
                Backend_ = CaptureTag + " / NVENC H.264";
            }
            else if (HasMf)
            {
                Desc += "mfh264enc name=encoder low-latency=true gop-size=-1 bitrate=" + std::to_string(Kbps) +
                    " ! h264parse name=parsed config-interval=-1 ! "
                    "video/x-h264,stream-format=byte-stream,alignment=au ! ";
                Codec_ = "h264";
                Backend_ = CaptureTag + " / MF H.264";
            }
            else
            {
                Desc += "d3d11download ! videoconvert ! video/x-raw,format=I420 ! openh264enc name=encoder "
                        "complexity=low rate-control=bitrate enable-frame-skip=true bitrate=" +
                    std::to_string(Kbps * 1000u) +
                    " ! h264parse name=parsed config-interval=-1 ! "
                    "video/x-h264,stream-format=byte-stream,alignment=au ! ";
                Codec_ = "h264";
                Backend_ = CaptureTag + " / OpenH264";
            }
            Desc += "appsink name=sink sync=false async=false emit-signals=false max-buffers=2 drop=false";

            GError* Err = nullptr;
            Pipeline_ = gst_parse_launch(Desc.c_str(), &Err);
            if (Err || !Pipeline_)
            {
                const std::string Msg = Err ? Err->message : "cannot build direct stream pipeline";
                g_clear_error(&Err);
                if (Pipeline_)
                {
                    gst_object_unref(Pipeline_);
                    Pipeline_ = nullptr;
                }
                throw std::runtime_error(Msg);
            }
            Encoder_ = gst_bin_get_by_name(GST_BIN(Pipeline_), "encoder");
            Sink_ = gst_bin_get_by_name(GST_BIN(Pipeline_), "sink");
            if (UseWgc)
            {
                auto Capture = GstOwned(gst_bin_get_by_name(GST_BIN(Pipeline_), "capture"));
                gint64 Luid = 0;
                const bool HasLuid = Encoder_ &&
                    g_object_class_find_property(G_OBJECT_GET_CLASS(Encoder_), "adapter-luid") != nullptr;
                if (HasLuid)
                    g_object_get(Encoder_, "adapter-luid", &Luid, nullptr);
                NativeCapture_ = std::make_unique<WgcCapture>(Capture.get(), Pipeline_, Options_.Monitor,
                    HasLuid && Luid ? std::optional<std::int64_t>(Luid) : std::nullopt, Options_.Video,
                    Options_.CaptureHdr ? std::optional(Options_.SdrWhiteNits) : std::nullopt);
                if (!Options_.CaptureHdr && NativeCapture_->UsesDxgiDirtyRects())
                {
                    Backend_ = std::string("DXGI DirtyRect / ") +
                        (HasNvencHevc ? "NVENC H.265" : HasNvencAvc ? "NVENC H.264" : "Encoder");
                }
            }
            const auto Change = gst_element_set_state(Pipeline_, GST_STATE_PLAYING);
            if (Change == GST_STATE_CHANGE_FAILURE ||
                (Change == GST_STATE_CHANGE_ASYNC &&
                    gst_element_get_state(Pipeline_, nullptr, nullptr, 3 * GST_SECOND) == GST_STATE_CHANGE_FAILURE))
            {
                throw std::runtime_error("cannot start direct stream pipeline");
            }
            if (NativeCapture_)
                NativeCapture_->Start();
#endif
        }

        void ApplyEncoderBitrate(unsigned Kbps, bool RequestKey)
        {
            const unsigned Clamped = std::clamp(Kbps, 2000u, 500000u);
            CurrentBitrateKbps_.store(Clamped, std::memory_order_relaxed);
#ifdef _WIN32
            {
                std::scoped_lock SockLock(SockMutex_);
                if (ClientSock_ != INVALID_SOCKET)
                {
                    int SendBuf = ComputeDirectSendBufferBytes(Clamped);
                    setsockopt(ClientSock_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&SendBuf),
                        sizeof(SendBuf));
                }
            }
#endif
            {
                std::scoped_lock Lock(ForceKeyMutex_);
                if (!Encoder_ || Stopping_.load())
                    return;
                auto* Klass = G_OBJECT_GET_CLASS(Encoder_);
                if (g_object_class_find_property(Klass, "bitrate") != nullptr)
                {
                    if (UsesNvenc_)
                    {
                        // 升码率时先升 max-bitrate 再升 bitrate，降码率时先降 bitrate 再降 max-bitrate，
                        // 且不再动态改写 vbv-buffer-size，杜绝 NvEncReconfigureEncoder 失败触发 40~150ms 会话重建！
                        const bool HasMaxBitrate = g_object_class_find_property(Klass, "max-bitrate") != nullptr;
                        guint CurBitrate = 0;
                        g_object_get(Encoder_, "bitrate", &CurBitrate, nullptr);
                        if (HasMaxBitrate)
                        {
                            if (Clamped >= CurBitrate)
                            {
                                g_object_set(Encoder_, "max-bitrate", static_cast<guint>(Clamped),
                                    "bitrate", static_cast<guint>(Clamped), nullptr);
                            }
                            else
                            {
                                g_object_set(Encoder_, "bitrate", static_cast<guint>(Clamped),
                                    "max-bitrate", static_cast<guint>(Clamped), nullptr);
                            }
                        }
                        else
                        {
                            g_object_set(Encoder_, "bitrate", static_cast<guint>(Clamped), nullptr);
                        }
                    }
                    else if (Backend_.find("OpenH264") != std::string::npos)
                    {
                        g_object_set(Encoder_, "bitrate", static_cast<guint>(Clamped * 1000u), nullptr);
                    }
                    else
                    {
                        g_object_set(Encoder_, "bitrate", static_cast<guint>(Clamped), nullptr);
                    }
                }
            }
            if (RequestKey)
                ForceKeyframe();
        }

        void SetBitrateKbps(unsigned Kbps)
        {
            const unsigned Clamped = std::clamp(Kbps, 2000u, 500000u);
            TargetBitrateKbps_.store(Clamped, std::memory_order_relaxed);
            ApplyEncoderBitrate(Clamped, true);
        }

        void ForceKeyframe()
        {
            std::scoped_lock Lock(ForceKeyMutex_);
            if (!Encoder_ || Stopping_.load())
                return;
            // 直接向编码器 sink pad 下发单个 downstream FKU 事件：d3d11screencapturesrc 不处理 upstream FKU，
            // 直接投递到 GstVideoEncoder::sink_event 才能让 NVENC(gop-size=-1) 在下一帧立即输出单个 IDR。
            bool Sent = false;
            if (auto SinkPad = GstOwned(gst_element_get_static_pad(Encoder_, "sink")))
            {
                Sent = gst_pad_send_event(SinkPad.get(),
                    gst_video_event_new_downstream_force_key_unit(GST_CLOCK_TIME_NONE, GST_CLOCK_TIME_NONE,
                        GST_CLOCK_TIME_NONE, TRUE, 0)) != FALSE;
            }
            if (!Sent)
            {
                if (auto SrcPad = GstOwned(gst_element_get_static_pad(Encoder_, "src")))
                {
                    gst_pad_send_event(SrcPad.get(),
                        gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 0));
                }
            }
            if (NativeCapture_)
                NativeCapture_->ReplayLastFrame();
        }

        void Close()
        {
            if (Stopping_.exchange(true))
                return;
            CloseUdpEngine();
#ifdef _WIN32
            {
                std::scoped_lock Lock(SockMutex_);
                if (ClientSock_ != INVALID_SOCKET)
                    shutdown(ClientSock_, SD_BOTH);
            }
#endif
            {
                std::scoped_lock Lock(ForceKeyMutex_);
                if (NativeCapture_)
                    NativeCapture_->Stop();
                if (Pipeline_)
                    gst_element_set_state(Pipeline_, GST_STATE_NULL);
            }
            // 先回收 Worker_（InputThread_ 与 AudioThread_ 的唯一启动方），再依次回收子线程，彻底消除 SOCKET/管线 UAF 竞态。
            if (Worker_.joinable())
                Worker_.join();
            if (InputThread_.joinable())
                InputThread_.join();
            if (AudioThread_.joinable())
                AudioThread_.join();
#ifdef _WIN32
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
#endif
            {
                std::scoped_lock Lock(ForceKeyMutex_);
                TeardownPipeline();
            }
#ifdef _WIN32
            if (HighResTimerActive_)
            {
                timeEndPeriod(1);
                HighResTimerActive_ = false;
            }
#endif
        }

#ifdef _WIN32
        auto InitAesGcmKey(EVP_CIPHER_CTX* Ctx, bool Encrypt) const -> bool
        {
            if (Encrypt)
            {
                return EVP_EncryptInit_ex(Ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
                    EVP_CIPHER_CTX_ctrl(Ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(NonceSize), nullptr) == 1 &&
                    EVP_EncryptInit_ex(Ctx, nullptr, nullptr, Key_.data(), nullptr) == 1;
            }
            return EVP_DecryptInit_ex(Ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
                EVP_CIPHER_CTX_ctrl(Ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(NonceSize), nullptr) == 1 &&
                EVP_DecryptInit_ex(Ctx, nullptr, nullptr, Key_.data(), nullptr) == 1;
        }

        // 零拷贝两段式流式 AES-256-GCM 加密发送（复用预扩展密钥表，消除整帧 memcpy 与密钥重扩展开销）。
        auto SendPacket(SOCKET Sock, std::span<const std::uint8_t> Part1,
            std::span<const std::uint8_t> Part2 = {}, std::int64_t* OutSocketUs = nullptr) -> bool
        {
            std::scoped_lock Lock(SendMutex_);
            if (Stopping_.load() || Failed_.load() || !SharedEncCtx_)
                return false;
            const auto TotalPlain = Part1.size() + Part2.size();
            const auto CipherLen = static_cast<std::uint32_t>(TotalPlain + TagSize);
            SharedWireBuf_.resize(4 + CipherLen);
            WriteU32Be(SharedWireBuf_.data(), CipherLen);
            const auto Nonce = MakeNonce(HostToClientDir, SharedSendCounter_++);
            int OutLen1 = 0, OutLen2 = 0, FinalLen = 0;
            if (EVP_EncryptInit_ex(SharedEncCtx_.get(), nullptr, nullptr, nullptr, Nonce.data()) != 1)
                return false;
            if (!Part1.empty() &&
                EVP_EncryptUpdate(SharedEncCtx_.get(), SharedWireBuf_.data() + 4, &OutLen1, Part1.data(),
                    static_cast<int>(Part1.size())) != 1)
                return false;
            if (!Part2.empty() &&
                EVP_EncryptUpdate(SharedEncCtx_.get(), SharedWireBuf_.data() + 4 + OutLen1, &OutLen2, Part2.data(),
                    static_cast<int>(Part2.size())) != 1)
                return false;
            const int TotalOut = OutLen1 + OutLen2;
            if (EVP_EncryptFinal_ex(SharedEncCtx_.get(), SharedWireBuf_.data() + 4 + TotalOut, &FinalLen) != 1 ||
                EVP_CIPHER_CTX_ctrl(SharedEncCtx_.get(), EVP_CTRL_GCM_GET_TAG, static_cast<int>(TagSize),
                    SharedWireBuf_.data() + 4 + TotalOut + FinalLen) != 1)
                return false;
            const auto SockStart = OutSocketUs ? std::chrono::steady_clock::now()
                                               : std::chrono::steady_clock::time_point{};
            if (!SendAll(Sock, SharedWireBuf_.data(), SharedWireBuf_.size()))
                return false;
            if (OutSocketUs)
            {
                *OutSocketUs = std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - SockStart)
                                   .count();
            }
            BytesSent_.fetch_add(SharedWireBuf_.size(), std::memory_order_relaxed);
            return true;
        }

        auto RecvAndDecrypt(SOCKET Sock, EVP_CIPHER_CTX* Ctx, std::uint64_t& Counter,
            std::vector<std::uint8_t>& CipherBuf, std::vector<std::uint8_t>& PlainBuf) -> bool
        {
            std::uint8_t LenBuf[4]{};
            if (!RecvAll(Sock, LenBuf, 4))
                return false;
            const auto TotalLen = ReadU32Be(LenBuf);
            if (TotalLen < TagSize || TotalLen > MaxFrameBytes)
                return false;
            CipherBuf.resize(TotalLen);
            if (!RecvAll(Sock, CipherBuf.data(), TotalLen))
                return false;
            const auto PlainLen = TotalLen - TagSize;
            PlainBuf.resize(PlainLen);
            const auto Nonce = MakeNonce(ClientToHostDir, Counter++);
            int OutLen = 0, FinalLen = 0;
            if (EVP_DecryptInit_ex(Ctx, nullptr, nullptr, nullptr, Nonce.data()) != 1)
                return false;
            if (PlainLen > 0 &&
                EVP_DecryptUpdate(Ctx, PlainBuf.data(), &OutLen, CipherBuf.data(),
                    static_cast<int>(PlainLen)) != 1)
                return false;
            if (EVP_CIPHER_CTX_ctrl(Ctx, EVP_CTRL_GCM_SET_TAG, static_cast<int>(TagSize),
                    CipherBuf.data() + PlainLen) != 1)
                return false;
            if (EVP_DecryptFinal_ex(Ctx, PlainBuf.data() + OutLen, &FinalLen) != 1)
                return false;
            PlainBuf.resize(static_cast<std::size_t>(OutLen + FinalLen));
            return true;
        }

        void MarkFailed()
        {
            if (!Failed_.exchange(true))
            {
                if (Options_.OnFailed)
                    Options_.OnFailed();
            }
        }

        void RunInputReader(SOCKET Sock, std::uint64_t NextRecvSeq)
        {
            const ScopedDirectThreadPriority ThreadGuard(L"Games");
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
                    continue;
                const auto MsgType = PlainBuf[0];
                if (MsgType == MsgInput && PlainBuf.size() == 1 + InputPacket{}.size())
                {
                    if (const auto Event = DecodeInput(std::span(PlainBuf.data() + 1, InputPacket{}.size())))
                    {
                        if (Options_.OnInput)
                            Options_.OnInput(*Event);
                    }
                }
                else if (MsgType == MsgRequestKeyframe)
                {
                    ForceKeyframe();
                }
                else if (MsgType == MsgPing && PlainBuf.size() == 9)
                {
                    // 立即原样回传 8 字节客户端单调时间戳，实现亚毫秒级网络 RTT 实测
                    if (!SendPacket(Sock, PlainBuf))
                    {
                        MarkFailed();
                        break;
                    }
                }
                else if (MsgType == MsgAudioToggle && PlainBuf.size() >= 2)
                {
                    AudioEnabled_.store(PlainBuf[1] != 0, std::memory_order_relaxed);
                }
                else if (MsgType == MsgSetBitrate && PlainBuf.size() == 5)
                {
                    const auto RequestedKbps = ReadU32Be(PlainBuf.data() + 1);
                    SetBitrateKbps(RequestedKbps);
                }
                else if (MsgType == MsgVoiceUplink && PlainBuf.size() > 1)
                {
                    if (Options_.OnVoiceFrame)
                    {
                        Options_.OnVoiceFrame(std::span<const std::uint8_t>(PlainBuf.data() + 1, PlainBuf.size() - 1));
                    }
                }
            }
        }

        void SleepInterruptible(int TotalMs) const
        {
            for (int Elapsed = 0; Elapsed < TotalMs && !Stopping_.load() && !Failed_.load(); Elapsed += 25)
                std::this_thread::sleep_for(std::chrono::milliseconds(std::min(25, TotalMs - Elapsed)));
        }

        // 原生 Windows WASAPI Loopback 10ms 零编码延迟音频采集线程：自动适配默认播放设备切换。
        void RunAudioLoop(SOCKET Sock)
        {
            const ScopedDirectThreadPriority ThreadGuard(L"Pro Audio");
            const HRESULT ComHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            const bool ComOwned = SUCCEEDED(ComHr);
            struct ComGuard
            {
                bool Owned;
                ~ComGuard()
                {
                    if (Owned)
                        CoUninitialize();
                }
            } Cleanup{ComOwned};

            std::vector<std::int16_t> PcmBuffer;
            PcmBuffer.reserve(AudioChunkFrames * 8u);
            std::vector<std::uint8_t> AdpcmBuf;
            AdpcmBuf.reserve(6 + AudioChunkFrames);
            ImaChannel AdpcmLeft{}, AdpcmRight{};
            const std::uint8_t AudioHeader[1] = {MsgAudioAdpcm};

            while (!Stopping_.load() && !Failed_.load())
            {
                Microsoft::WRL::ComPtr<IMMDeviceEnumerator> Enumerator;
                if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                        IID_PPV_ARGS(Enumerator.GetAddressOf()))))
                {
                    SleepInterruptible(500);
                    continue;
                }
                Microsoft::WRL::ComPtr<IMMDevice> Device;
                if (FAILED(Enumerator->GetDefaultAudioEndpoint(eRender, eConsole, Device.GetAddressOf())) || !Device)
                {
                    SleepInterruptible(1500);
                    continue;
                }
                Microsoft::WRL::ComPtr<IAudioClient> Client;
                if (FAILED(Device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                        reinterpret_cast<void**>(Client.GetAddressOf()))) ||
                    !Client)
                {
                    SleepInterruptible(400);
                    continue;
                }
                WAVEFORMATEX* MixFormat = nullptr;
                if (FAILED(Client->GetMixFormat(&MixFormat)) || !MixFormat)
                {
                    SleepInterruptible(400);
                    continue;
                }
                struct FormatGuard
                {
                    WAVEFORMATEX* Ptr;
                    ~FormatGuard()
                    {
                        if (Ptr)
                            CoTaskMemFree(Ptr);
                    }
                } FmtCleanup{MixFormat};

                constexpr REFERENCE_TIME BufferDuration = 200000; // 20ms 环形缓冲
                if (FAILED(Client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                        BufferDuration, 0, MixFormat, nullptr)))
                {
                    SleepInterruptible(400);
                    continue;
                }
                Microsoft::WRL::ComPtr<IAudioCaptureClient> Capture;
                if (FAILED(Client->GetService(IID_PPV_ARGS(Capture.GetAddressOf()))) || !Capture ||
                    FAILED(Client->Start()))
                {
                    SleepInterruptible(400);
                    continue;
                }

                PcmBuffer.clear();
                AudioResampleState Resample{};
                unsigned SilentChunks = 0;
                while (!Stopping_.load() && !Failed_.load())
                {
                    UINT32 PacketLen = 0;
                    HRESULT Hr = Capture->GetNextPacketSize(&PacketLen);
                    if (FAILED(Hr))
                        break;
                    if (PacketLen == 0)
                    {
                        std::this_thread::sleep_for(std::chrono::milliseconds(4));
                        continue;
                    }
                    while (PacketLen > 0 && !Stopping_.load() && !Failed_.load())
                    {
                        BYTE* Data = nullptr;
                        UINT32 FramesAvail = 0;
                        DWORD Flags = 0;
                        Hr = Capture->GetBuffer(&Data, &FramesAvail, &Flags, nullptr, nullptr);
                        if (FAILED(Hr))
                            break;
                        const bool Silent = (Flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                        if (AudioEnabled_.load(std::memory_order_relaxed))
                        {
                            if (Silent)
                            {
                                ++SilentChunks;
                            }
                            else
                            {
                                SilentChunks = 0;
                            }
                            // 持续静音超过 300ms 时暂停发包节省无线空口，音频恢复瞬间立即续传
                            if (SilentChunks < 30)
                            {
                                AppendStereoS16(Data, FramesAvail, Flags, MixFormat, Resample, PcmBuffer);
                            }
                        }
                        else
                        {
                            PcmBuffer.clear();
                        }
                        Capture->ReleaseBuffer(FramesAvail);

                        constexpr std::size_t ChunkSamples = AudioChunkFrames * 2u;
                        std::size_t Consumed = 0;
                        while (PcmBuffer.size() - Consumed >= ChunkSamples && !Stopping_.load() && !Failed_.load())
                        {
                            EncodeStereoImaBlock(PcmBuffer.data() + Consumed, AudioChunkFrames, AdpcmLeft,
                                AdpcmRight, AdpcmBuf);
                            if (UdpClientActive_.load(std::memory_order_acquire))
                            {
                                SendUdpControlOrAudio(UdpKindAudioAdpcm, AdpcmBuf);
                            }
                            else if (!SendPacket(Sock, AudioHeader, AdpcmBuf))
                            {
                                MarkFailed();
                                break;
                            }
                            Consumed += ChunkSamples;
                        }
                        if (Consumed > 0)
                        {
                            PcmBuffer.erase(PcmBuffer.begin(),
                                PcmBuffer.begin() + static_cast<std::ptrdiff_t>(Consumed));
                        }
                        Hr = Capture->GetNextPacketSize(&PacketLen);
                        if (FAILED(Hr))
                            break;
                    }
                    if (FAILED(Hr))
                        break;
                }
                Client->Stop();
                if (!Stopping_.load() && !Failed_.load())
                {
                    // 默认播放设备变更（如插拔耳机）后自动无缝重连新设备
                    SleepInterruptible(250);
                }
            }
        }

        void RunWorker()
        {
            const ScopedDirectThreadPriority ThreadGuard(L"Games");
            struct DisplayAwakeGuard
            {
                DisplayAwakeGuard() { SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED); }
                ~DisplayAwakeGuard() { SetThreadExecutionState(ES_CONTINUOUS); }
            } const AwakeGuard;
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
                    break;
            }
            if (!ReadyToAccept || Stopping_.load())
            {
                MarkFailed();
                return;
            }
            SOCKET Accepted = accept(ListenSock_, nullptr, nullptr);
            if (Accepted == INVALID_SOCKET || Stopping_.load())
            {
                if (Accepted != INVALID_SOCKET)
                    closesocket(Accepted);
                MarkFailed();
                return;
            }
            {
                std::scoped_lock Lock(SockMutex_);
                if (Stopping_.load())
                {
                    closesocket(Accepted);
                    return;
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
            WSAIoctl(Accepted, SIO_KEEPALIVE_VALS, &KeepAlive, sizeof(KeepAlive), nullptr, 0, &KeepAliveBytes,
                nullptr, nullptr);
            // 动态匹配目标码率的 TCP 发送缓冲（128KB~1MB），低码率保极限低队列、500Mbps 高码率不触发 TCP 窗口限速
            int SendBuf = ComputeDirectSendBufferBytes(TargetBitrateKbps_.load(std::memory_order_relaxed));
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
                return;
            }
            std::uint64_t RecvCounter = 0;
            std::vector<std::uint8_t> CipherBuf;
            std::vector<std::uint8_t> PlainBuf;
            if (!RecvAndDecrypt(Accepted, AuthCtx.get(), RecvCounter, CipherBuf, PlainBuf) || !PlainBuf.empty())
            {
                MarkFailed();
                return;
            }
            DWORD NoRecvTimeout = 0;
            setsockopt(Accepted, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&NoRecvTimeout),
                sizeof(NoRecvTimeout));
            Connected_.store(true);
            {
                std::scoped_lock Lock(SockMutex_);
                if (Stopping_.load())
                    return;
                InputThread_ = std::thread([this, Accepted, RecvCounter] { RunInputReader(Accepted, RecvCounter); });
                if (Options_.ShareAudio)
                {
                    AudioThread_ = std::thread([this, Accepted] { RunAudioLoop(Accepted); });
                }
            }
            ForceKeyframe();

            bool GotFirstKeyframe = false;
            bool RetriedWgc = NativeCapture_ != nullptr;
            const auto StartClock = std::chrono::steady_clock::now();
            auto LastInitKeyReq = StartClock;
            auto LastCongestionCut = StartClock;
            auto CleanSince = StartClock;
            std::array<std::uint8_t, 10> VideoHeader{};

            auto Bus = Pipeline_ ? GstOwned(gst_element_get_bus(Pipeline_)) : GstOwned(static_cast<GstBus*>(nullptr));
            while (!Stopping_.load() && !Failed_.load())
            {
                if (const unsigned PendingKbps = UdpPendingBitrateKbps_.exchange(0u, std::memory_order_acq_rel);
                    PendingKbps != 0u)
                {
                    ApplyEncoderBitrate(PendingKbps, false);
                }
                if (UdpForceKeyPending_.exchange(false, std::memory_order_acq_rel))
                {
                    ForceKeyframe();
                }
                std::optional<MonitorSwitchRequest> PendingSwitch;
                {
                    std::scoped_lock Lock(SwitchMutex_);
                    if (PendingSwitch_)
                    {
                        PendingSwitch = std::exchange(PendingSwitch_, std::nullopt);
                    }
                }
                if (PendingSwitch)
                {
                    try
                    {
                        {
                            std::scoped_lock Lock(ForceKeyMutex_);
                            TeardownPipeline();
                            Options_.Monitor = PendingSwitch->Monitor;
                            Options_.Video.MaxWidth = PendingSwitch->Width;
                            Options_.Video.MaxHeight = PendingSwitch->Height;
                            BuildPipeline(false, Codec_ == "h265");
                            Bus = Pipeline_ ? GstOwned(gst_element_get_bus(Pipeline_))
                                            : GstOwned(static_cast<GstBus*>(nullptr));
                        }
                        GotFirstKeyframe = false;
                        RetriedWgc = NativeCapture_ != nullptr;
                        std::array<std::uint8_t, 13> Notice{};
                        Notice[0] = MsgDisplayChanged;
                        WriteU32Be(Notice.data() + 1, PendingSwitch->Width);
                        WriteU32Be(Notice.data() + 5, PendingSwitch->Height);
                        WriteU32Be(Notice.data() + 9, PendingSwitch->DisplayId);
                        if (!SendPacket(Accepted, Notice))
                        {
                            MarkFailed();
                            break;
                        }
                        ForceKeyframe();
                    }
                    catch (...)
                    {
                        MarkFailed();
                        break;
                    }
                }
                GstSample* Sample = Sink_ ? gst_app_sink_try_pull_sample(GST_APP_SINK(Sink_), 5 * GST_MSECOND) : nullptr;
                if (!Sample)
                {
                    bool PipelineDead = false;
                    if (Bus)
                    {
                        if (GstMessage* Msg = gst_bus_pop_filtered(Bus.get(),
                                static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS)))
                        {
                            gst_message_unref(Msg);
                            PipelineDead = true;
                        }
                    }
                    const bool StalledFirstFrame = !GotFirstKeyframe &&
                        (std::chrono::steady_clock::now() - StartClock >= std::chrono::milliseconds(1600));
                    if (!RetriedWgc && (PipelineDead || StalledFirstFrame))
                    {
                        // 虚拟屏或跨显卡 DXGI 采集首帧黑屏/出错时，自动热切换至同 GPU LUID 的 WGC 采集
                        RetriedWgc = true;
                        try
                        {
                            std::scoped_lock Lock(ForceKeyMutex_);
                            TeardownPipeline();
                            BuildPipeline(true, Codec_ == "h265");
                            Bus = Pipeline_ ? GstOwned(gst_element_get_bus(Pipeline_))
                                            : GstOwned(static_cast<GstBus*>(nullptr));
                        }
                        catch (...)
                        {
                            MarkFailed();
                            break;
                        }
                        ForceKeyframe();
                        continue;
                    }
                    if (PipelineDead)
                    {
                        MarkFailed();
                        break;
                    }
                    continue;
                }
                std::unique_ptr<GstSample, decltype(&gst_sample_unref)> Guard(Sample, gst_sample_unref);
                GstBuffer* Buf = gst_sample_get_buffer(Sample);
                if (!Buf)
                    continue;
                const bool IsKey = !GST_BUFFER_FLAG_IS_SET(Buf, GST_BUFFER_FLAG_DELTA_UNIT);
                if (!GotFirstKeyframe)
                {
                    if (!IsKey)
                    {
                        const auto Now = std::chrono::steady_clock::now();
                        if (Now - LastInitKeyReq >= std::chrono::milliseconds(100))
                        {
                            LastInitKeyReq = Now;
                            ForceKeyframe();
                        }
                        continue;
                    }
                    GotFirstKeyframe = true;
                }
                GstMapInfo Map{};
                if (!gst_buffer_map(Buf, &Map, GST_MAP_READ))
                    continue;
                const auto SendStart = std::chrono::steady_clock::now();
                const auto NowUs = static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(SendStart - StartClock).count());
                VideoHeader[0] = MsgVideoAu;
                WriteU64Be(VideoHeader.data() + 1, NowUs);
                VideoHeader[9] = IsKey ? 1u : 0u;
                std::int64_t SendUs = 0;
                bool Sent = true;
                bool UsedTcp = false;
                constexpr std::size_t MaxUdpCipherFrameBytes =
                    lr::ReedSolomonFec::MaxDataShards * UdpMaxShardPayload;
                const std::size_t CipherLen = NonceSize + VideoHeader.size() + Map.size + TagSize;
                if (UdpClientActive_.load(std::memory_order_acquire) && CipherLen <= MaxUdpCipherFrameBytes)
                {
                    // 网络 I/O 与计算双池分离：先用预扩展 AES-256-GCM 整帧加密，再投递有序计算 strand 执行 AVX2 RS-FEC 分片，
                    // 最后由 Boost.Asio 网络 strand 非阻塞 UDP 发送（<=64 片保证全量 RS-FEC + 全 64-bit NACK 覆盖；
                    // 超大 4K 关键帧自动无缝走已有 TCP 控制通道避免截断与 NACK 盲区）
                    const std::uint32_t FrameId = ++UdpFrameSeq_;
                    const std::uint32_t TsUs32 = static_cast<std::uint32_t>(NowUs & 0xFFFFFFFFull);
                    if (!DispatchUdpVideoFrame(FrameId, VideoHeader, {Map.data, Map.size}, IsKey, TsUs32))
                    {
                        UsedTcp = true;
                        Sent = SendPacket(Accepted, VideoHeader, {Map.data, Map.size}, &SendUs);
                    }
                }
                else
                {
                    UsedTcp = true;
                    Sent = SendPacket(Accepted, VideoHeader, {Map.data, Map.size}, &SendUs);
                }
                gst_buffer_unmap(Buf, &Map);

                if (!Sent)
                {
                    MarkFailed();
                    break;
                }
                const auto SendEnd = std::chrono::steady_clock::now();
                // 3ms 级零缓冲膨胀 AIMD：仅在纯 TCP 视频路径生效，避免 UDP 激活时（SendUs=0）与 UDP 反馈码率控制冲突
                if (UsedTcp && !UdpClientActive_.load(std::memory_order_acquire))
                {
                    if (!IsKey && SendUs > 2500)
                    {
                        CleanSince = SendEnd;
                        if (SendEnd - LastCongestionCut >= std::chrono::milliseconds(180))
                        {
                            const unsigned Cur = CurrentBitrateKbps_.load(std::memory_order_relaxed);
                            const unsigned Floor = std::min(6000u, TargetBitrateKbps_.load(std::memory_order_relaxed));
                            const unsigned Next = std::max(Floor, (Cur * 17u) / 20u);
                            if (Next < Cur)
                            {
                                ApplyEncoderBitrate(Next, false);
                                LastCongestionCut = SendEnd;
                            }
                        }
                    }
                    else if (SendUs < 1200 && SendEnd - CleanSince >= std::chrono::milliseconds(600))
                    {
                        const unsigned Cur = CurrentBitrateKbps_.load(std::memory_order_relaxed);
                        const unsigned Target = TargetBitrateKbps_.load(std::memory_order_relaxed);
                        if (Cur < Target)
                        {
                            const unsigned Next = std::min(Target, Cur + std::max(1000u, Cur / 10u));
                            ApplyEncoderBitrate(Next, false);
                        }
                        CleanSince = SendEnd;
                    }
                }
                Frames_.fetch_add(1, std::memory_order_relaxed);
            }
        }
#endif

        struct MonitorSwitchRequest
        {
            std::uintptr_t Monitor = 0;
            unsigned Width = 0;
            unsigned Height = 0;
            unsigned DisplayId = 0;
        };

        void SwitchMonitor(std::uintptr_t Monitor, unsigned Width, unsigned Height, unsigned DisplayId)
        {
            if (Stopping_.load() || Failed_.load() || !Monitor || Width < 64 || Height < 64)
                return;
            std::scoped_lock Lock(SwitchMutex_);
            PendingSwitch_ = MonitorSwitchRequest{Monitor, Width, Height, DisplayId};
        }

        MobileDirectOptions Options_;
        std::mutex SwitchMutex_;
        std::optional<MonitorSwitchRequest> PendingSwitch_;
        std::array<std::uint8_t, KeySize> Key_{};
        std::string KeyB64_;
        std::string Backend_;
        std::string Codec_ = "h264";
        bool UsesNvenc_ = false;
        bool ActiveHdr10_ = false;
        bool HighResTimerActive_ = false;
        struct UdpFrameCacheEntry
        {
            std::uint32_t FrameId = 0;
            std::shared_ptr<const std::vector<std::vector<std::uint8_t>>> Shards;
        };

        void InitUdpEngine()
        {
            namespace asio = boost::asio;
            using asio::ip::udp;
            auto& Io = lr::AsyncRuntime::Shared().IoContext();
            UdpStrand_.emplace(asio::make_strand(Io));
            UdpComputeStrand_.emplace(asio::make_strand(lr::AsyncRuntime::Shared().ComputePool()));
            UdpSocket_ = std::make_shared<udp::socket>(Io);
            boost::system::error_code Ec;
            UdpSocket_->open(udp::v4(), Ec);
            if (Ec)
                return;
            const auto BindIp = Options_.Local.Value == 0
                ? asio::ip::address_v4::any()
                : asio::ip::address_v4(Options_.Local.Value);
            UdpSocket_->bind(udp::endpoint(BindIp, Port_), Ec);
            if (Ec)
                UdpSocket_->bind(udp::endpoint(BindIp, 0), Ec);
            if (Ec)
                UdpSocket_->bind(udp::endpoint(asio::ip::address_v4::any(), 0), Ec);
            if (Ec)
            {
                UdpSocket_.reset();
                return;
            }
            UdpSocket_->set_option(asio::socket_base::send_buffer_size(2 * 1024 * 1024), Ec);
            UdpSocket_->set_option(asio::socket_base::receive_buffer_size(512 * 1024), Ec);
            const int Tos = 0xB8;
            (void)::setsockopt(UdpSocket_->native_handle(), IPPROTO_IP, IP_TOS,
                reinterpret_cast<const char*>(&Tos), sizeof(Tos));
            UdpPort_ = UdpSocket_->local_endpoint().port();

            UdpEncCtx_.reset(EVP_CIPHER_CTX_new());
            if (UdpEncCtx_)
                (void)InitAesGcmKey(UdpEncCtx_.get(), true);

            UdpAliveToken_ = std::make_shared<std::atomic_bool>(true);
            auto Self = shared_from_this();
            auto Sock = UdpSocket_;
            auto Alive = UdpAliveToken_;
            asio::co_spawn(*UdpStrand_,
                [Self, Sock, Alive]() -> asio::awaitable<void>
                {
                    co_await Self->RunUdpRecvLoop(Sock, Alive);
                },
                asio::detached);
        }

        void CloseUdpEngine()
        {
            if (UdpAliveToken_)
                UdpAliveToken_->store(false, std::memory_order_release);
            UdpClientActive_.store(false, std::memory_order_release);
            if (UdpSocket_ && UdpStrand_)
            {
                auto Sock = UdpSocket_;
                boost::asio::post(*UdpStrand_,
                    [Sock]()
                    {
                        boost::system::error_code Ec;
                        Sock->close(Ec);
                    });
            }
        }

        auto AuthenticateUdpPacket(std::span<const std::uint8_t> Data) const noexcept -> bool
        {
            if (Data.size() < 12 || Data[0] != 'L' || Data[1] != 'U')
                return false;
            const std::size_t BodyLen = Data.size() - 8;
            const std::uint64_t Expected = lr::SipHash13(SipKey0_, SipKey1_, Data.subspan(0, BodyLen));
            std::uint64_t Actual = 0;
            for (std::size_t I = 0; I < 8; ++I)
                Actual = (Actual << 8) | Data[BodyLen + I];
            return Expected == Actual;
        }

        auto RunUdpRecvLoop(std::shared_ptr<boost::asio::ip::udp::socket> Sock,
            std::shared_ptr<std::atomic_bool> Alive) -> boost::asio::awaitable<void>
        {
            namespace asio = boost::asio;
            using asio::ip::udp;
            std::array<std::uint8_t, 2048> Buf{};
            udp::endpoint Sender;
            while (Alive->load(std::memory_order_acquire) && !Stopping_.load(std::memory_order_acquire))
            {
                auto [Ec, Bytes] = co_await Sock->async_receive_from(asio::buffer(Buf), Sender,
                    asio::as_tuple(asio::use_awaitable));
                if (Ec)
                {
                    if (!Alive->load(std::memory_order_acquire) || Ec == asio::error::operation_aborted)
                        break;
                    continue;
                }
                const auto Span = std::span<const std::uint8_t>(Buf.data(), Bytes);
                if (!AuthenticateUdpPacket(Span))
                    continue;
                const std::uint8_t Kind = Span[2];
                const auto Payload = Span.subspan(4, Span.size() - 12);

                if (Kind == UdpKindClientHello)
                {
                    {
                        std::scoped_lock Guard(UdpPeerMutex_);
                        UdpPeerEndpoint_ = Sender;
                    }
                    UdpClientActive_.store(true, std::memory_order_release);
                    UdpForceKeyPending_.store(true, std::memory_order_release);
                    // 回发 Pong 确认 UDP+FEC 通道握手成功
                    SendUdpControlOrAudio(UdpKindPong, Payload);
                }
                else if (Kind == UdpKindClientInput && Payload.size() == InputPacket{}.size())
                {
                    if (const auto Event = DecodeInput(Payload))
                    {
                        if (Options_.OnInput)
                            Options_.OnInput(*Event);
                    }
                }
                else if (Kind == UdpKindClientPing && Payload.size() == 8)
                {
                    SendUdpControlOrAudio(UdpKindPong, Payload);
                }
                else if (Kind == UdpKindClientKeyframe)
                {
                    UdpForceKeyPending_.store(true, std::memory_order_release);
                }
                else if (Kind == UdpKindClientVoice && !Payload.empty())
                {
                    if (Options_.OnVoiceFrame)
                        Options_.OnVoiceFrame(Payload);
                }
                else if (Kind == UdpKindClientNack && Payload.size() >= 12)
                {
                    const std::uint32_t FrameId = ReadU32Be(Payload.data());
                    std::uint64_t MissingMask = 0;
                    for (std::size_t I = 0; I < 8; ++I)
                        MissingMask = (MissingMask << 8) | Payload[4 + I];
                    RetransmitNackShards(FrameId, MissingMask);
                }
                else if (Kind == UdpKindClientFeedback && Payload.size() >= 10)
                {
                    // [RttUs(4) + LossPermille(2) + RxKbps(4)] -> 自适应 RS-FEC 冗余度与动态码率平滑升降
                    const std::uint32_t RttUs = ReadU32Be(Payload.data());
                    const std::uint16_t LossPermille =
                        static_cast<std::uint16_t>((std::uint16_t{Payload[4]} << 8) | Payload[5]);
                    const unsigned TargetFec = LossPermille == 0
                        ? 8u
                        : std::clamp<unsigned>(10u + (LossPermille / 8u), 12u, 40u);
                    AdaptiveFecPercent_.store(TargetFec, std::memory_order_relaxed);
                    const unsigned Cur = CurrentBitrateKbps_.load(std::memory_order_relaxed);
                    const unsigned Target = TargetBitrateKbps_.load(std::memory_order_relaxed);
                    if (LossPermille >= 25u || RttUs > 25000u)
                    {
                        const unsigned Floor = std::min(6000u, Target);
                        const unsigned Next = std::max(Floor, (Cur * 85u) / 100u);
                        if (Next < Cur)
                            UdpPendingBitrateKbps_.store(Next, std::memory_order_release);
                    }
                    else if (LossPermille == 0 && RttUs < 8000u && Cur < Target)
                    {
                        const unsigned Next = std::min(Target, Cur + std::max(1500u, Cur / 10u));
                        UdpPendingBitrateKbps_.store(Next, std::memory_order_release);
                    }
                }
            }
        }

        void RetransmitNackShards(std::uint32_t FrameId, std::uint64_t MissingMask)
        {
            if (!UdpSocket_ || !UdpStrand_ || !UdpClientActive_.load(std::memory_order_acquire))
                return;
            boost::asio::ip::udp::endpoint Peer;
            {
                std::scoped_lock Guard(UdpPeerMutex_);
                Peer = UdpPeerEndpoint_;
            }
            std::shared_ptr<const std::vector<std::vector<std::uint8_t>>> CachedShards;
            {
                std::scoped_lock Guard(UdpNackMutex_);
                for (const auto& Entry : UdpNackRing_)
                {
                    if (Entry.FrameId == FrameId)
                    {
                        CachedShards = Entry.Shards;
                        break;
                    }
                }
            }
            if (!CachedShards || CachedShards->empty())
                return;
            auto Sock = UdpSocket_;
            auto Alive = UdpAliveToken_;
            boost::asio::post(*UdpStrand_,
                [Sock, Alive, Peer, CachedShards, MissingMask]()
                {
                    if (!Alive->load(std::memory_order_acquire) || !Sock->is_open())
                        return;
                    boost::system::error_code Ec;
                    const std::size_t Count = std::min<std::size_t>(CachedShards->size(), 64u);
                    for (std::size_t I = 0; I < Count; ++I)
                    {
                        if ((MissingMask & (1ull << I)) != 0)
                            Sock->send_to(boost::asio::buffer((*CachedShards)[I]), Peer, 0, Ec);
                    }
                });
        }

        void SendUdpControlOrAudio(std::uint8_t Kind, std::span<const std::uint8_t> Payload)
        {
            if (!UdpSocket_ || !UdpStrand_ || !UdpClientActive_.load(std::memory_order_acquire))
                return;
            boost::asio::ip::udp::endpoint Peer;
            {
                std::scoped_lock Guard(UdpPeerMutex_);
                Peer = UdpPeerEndpoint_;
            }
            auto Packet = std::make_shared<std::vector<std::uint8_t>>(4 + Payload.size() + 8);
            (*Packet)[0] = 'L';
            (*Packet)[1] = 'U';
            (*Packet)[2] = Kind;
            (*Packet)[3] = 0;
            if (!Payload.empty())
                std::copy(Payload.begin(), Payload.end(), Packet->begin() + 4);
            const std::uint64_t Mac = lr::SipHash13(SipKey0_, SipKey1_,
                std::span<const std::uint8_t>(Packet->data(), 4 + Payload.size()));
            WriteU64Be(Packet->data() + 4 + Payload.size(), Mac);
            auto Sock = UdpSocket_;
            auto Alive = UdpAliveToken_;
            boost::asio::post(*UdpStrand_,
                [Sock, Alive, Peer, Packet]()
                {
                    if (!Alive->load(std::memory_order_acquire) || !Sock->is_open())
                        return;
                    boost::system::error_code Ec;
                    Sock->send_to(boost::asio::buffer(*Packet), Peer, 0, Ec);
                });
        }

        auto DispatchUdpVideoFrame(std::uint32_t FrameId, std::span<const std::uint8_t> Header,
            std::span<const std::uint8_t> Payload, bool IsKey, std::uint32_t TsUs32) -> bool
        {
            if (!UdpSocket_ || !UdpStrand_ || !UdpComputeStrand_ || !UdpEncCtx_ ||
                !UdpClientActive_.load(std::memory_order_acquire))
                return false;
            const std::size_t PlainLen = Header.size() + Payload.size();
            const std::size_t CipherLen = NonceSize + PlainLen + TagSize;
            if (CipherLen > lr::ReedSolomonFec::MaxDataShards * UdpMaxShardPayload)
                return false;
            // 1) 在视频热路径单次整帧 AES-256-GCM 加密（输出 [Nonce(12) + Ciphertext + Tag(16)]）
            auto CipherFrame = std::make_shared<std::vector<std::uint8_t>>(CipherLen);
            const auto Nonce = MakeNonce(HostToClientDir, ++UdpCryptoCounter_);
            std::copy(Nonce.begin(), Nonce.end(), CipherFrame->begin());
            int Out1 = 0, Out2 = 0, FinalLen = 0;
            if (EVP_EncryptInit_ex(UdpEncCtx_.get(), nullptr, nullptr, nullptr, Nonce.data()) != 1 ||
                EVP_EncryptUpdate(UdpEncCtx_.get(), CipherFrame->data() + NonceSize, &Out1,
                    Header.data(), static_cast<int>(Header.size())) != 1 ||
                EVP_EncryptUpdate(UdpEncCtx_.get(), CipherFrame->data() + NonceSize + Out1, &Out2,
                    Payload.data(), static_cast<int>(Payload.size())) != 1 ||
                EVP_EncryptFinal_ex(UdpEncCtx_.get(), CipherFrame->data() + NonceSize + Out1 + Out2, &FinalLen) != 1 ||
                EVP_CIPHER_CTX_ctrl(UdpEncCtx_.get(), EVP_CTRL_GCM_GET_TAG, static_cast<int>(TagSize),
                    CipherFrame->data() + NonceSize + Out1 + Out2 + FinalLen) != 1)
            {
                return false;
            }
            BytesSent_.fetch_add(CipherFrame->size(), std::memory_order_relaxed);

            boost::asio::ip::udp::endpoint Peer;
            {
                std::scoped_lock Guard(UdpPeerMutex_);
                Peer = UdpPeerEndpoint_;
            }
            const unsigned FecPct = IsKey
                ? std::max(20u, AdaptiveFecPercent_.load(std::memory_order_relaxed))
                : AdaptiveFecPercent_.load(std::memory_order_relaxed);
            auto Sock = UdpSocket_;
            auto Alive = UdpAliveToken_;
            auto Strand = *UdpStrand_;
            const std::uint64_t K0 = SipKey0_;
            const std::uint64_t K1 = SipKey1_;

            // 2) 卸载到有序 ComputeStrand 执行 AVX2 GF(2^8) Reed-Solomon FEC 分片计算（严禁阻塞采集/网络线程，且保帧序）
            auto Self = shared_from_this();
            boost::asio::post(*UdpComputeStrand_,
                [Self, Sock, Alive, Strand, Peer, CipherFrame, FrameId, IsKey, TsUs32, FecPct, K0, K1]()
                {
                    if (!Alive->load(std::memory_order_acquire) || Self->Stopping_.load(std::memory_order_acquire))
                        return;
                    const std::size_t TotalLen = CipherFrame->size();
                    const std::size_t DataShards = std::clamp<std::size_t>(
                        (TotalLen + UdpMaxShardPayload - 1) / UdpMaxShardPayload, 1u,
                        lr::ReedSolomonFec::MaxDataShards);
                    const std::size_t ShardSize = (TotalLen + DataShards - 1) / DataShards;
                    const std::size_t ParityShards = std::clamp<std::size_t>(
                        (DataShards * FecPct + 99u) / 100u, 1u, lr::ReedSolomonFec::MaxParityShards);

                    const std::size_t TotalShards = DataShards + ParityShards;
                    auto Shards = std::make_shared<std::vector<std::vector<std::uint8_t>>>();
                    Shards->resize(TotalShards);
                    std::vector<std::span<const std::uint8_t>> DataViews;
                    std::vector<std::span<std::uint8_t>> ParityViews;
                    DataViews.reserve(DataShards);
                    ParityViews.reserve(ParityShards);

                    for (std::size_t I = 0; I < TotalShards; ++I)
                    {
                        auto& Pkt = (*Shards)[I];
                        Pkt.assign(UdpShardHeaderSize + ShardSize, 0);
                        Pkt[0] = 'L';
                        Pkt[1] = 'U';
                        Pkt[2] = UdpKindVideoShard;
                        Pkt[3] = static_cast<std::uint8_t>((IsKey ? 1u : 0u) | (I >= DataShards ? 2u : 0u));
                        WriteU32Be(Pkt.data() + 4, FrameId);
                        Pkt[8] = static_cast<std::uint8_t>(I);
                        Pkt[9] = static_cast<std::uint8_t>(DataShards);
                        Pkt[10] = static_cast<std::uint8_t>(ParityShards);
                        Pkt[11] = 0;
                        WriteU32Be(Pkt.data() + 12, static_cast<std::uint32_t>(TotalLen));
                        WriteU32Be(Pkt.data() + 16, TsUs32);
                        if (I < DataShards)
                        {
                            const std::size_t Offset = I * ShardSize;
                            if (Offset < TotalLen)
                            {
                                const std::size_t CopyLen = std::min(ShardSize, TotalLen - Offset);
                                std::memcpy(Pkt.data() + UdpShardHeaderSize, CipherFrame->data() + Offset, CopyLen);
                            }
                            DataViews.emplace_back(Pkt.data() + UdpShardHeaderSize, ShardSize);
                        }
                        else
                        {
                            ParityViews.emplace_back(Pkt.data() + UdpShardHeaderSize, ShardSize);
                        }
                    }

                    const auto& Fec = lr::ReedSolomonFec::Cached(DataShards, ParityShards);
                    (void)Fec.Encode(DataViews, ParityViews);

                    // 为每个分片写入 64 位 SipHash-1-3 认证标签（覆盖头部前 20B + 分片载荷）
                    for (std::size_t I = 0; I < TotalShards; ++I)
                    {
                        auto& Pkt = (*Shards)[I];
                        std::uint64_t Mac = lr::SipHash13(K0, K1, std::span<const std::uint8_t>(Pkt.data(), 20));
                        Mac ^= lr::SipHash13(K0 ^ 0x9E3779B97F4A7C15ull, K1,
                            std::span<const std::uint8_t>(Pkt.data() + UdpShardHeaderSize, ShardSize));
                        WriteU64Be(Pkt.data() + 20, Mac);
                    }

                    // 零拷贝共享存入 NACK 环形缓存供丢包选择性补发
                    std::shared_ptr<const std::vector<std::vector<std::uint8_t>>> ConstShards = Shards;
                    {
                        std::scoped_lock Guard(Self->UdpNackMutex_);
                        if (Self->UdpNackRing_.size() >= UdpNackHistoryFrames)
                            Self->UdpNackRing_.erase(Self->UdpNackRing_.begin());
                        Self->UdpNackRing_.push_back(UdpFrameCacheEntry{FrameId, ConstShards});
                    }

                    // 3) 投递回 Boost.Asio 网络 strand 有序非阻塞发送
                    boost::asio::post(Strand,
                        [Sock, Alive, Peer, ConstShards]()
                        {
                            if (!Alive->load(std::memory_order_acquire) || !Sock->is_open())
                                return;
                            boost::system::error_code Ec;
                            for (const auto& Pkt : *ConstShards)
                                Sock->send_to(boost::asio::buffer(Pkt), Peer, 0, Ec);
                        });
                });
            return true;
        }

        std::uint16_t Port_ = 0;
        std::uint16_t UdpPort_ = 0;
        std::uint64_t SipKey0_ = 0;
        std::uint64_t SipKey1_ = 0;
        std::optional<boost::asio::strand<boost::asio::io_context::executor_type>> UdpStrand_;
        std::optional<boost::asio::strand<boost::asio::thread_pool::executor_type>> UdpComputeStrand_;
        std::shared_ptr<boost::asio::ip::udp::socket> UdpSocket_;
        std::shared_ptr<std::atomic_bool> UdpAliveToken_;
        std::mutex UdpPeerMutex_;
        boost::asio::ip::udp::endpoint UdpPeerEndpoint_;
        std::atomic_bool UdpClientActive_{false};
        std::atomic_bool UdpForceKeyPending_{false};
        std::atomic<unsigned> UdpPendingBitrateKbps_{0u};
        std::atomic<unsigned> AdaptiveFecPercent_{10u};
        std::uint32_t UdpFrameSeq_ = 0;
        std::uint64_t UdpCryptoCounter_ = 0x100000000ull;
        std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> UdpEncCtx_{
            nullptr, EVP_CIPHER_CTX_free};
        std::mutex UdpNackMutex_;
        std::vector<UdpFrameCacheEntry> UdpNackRing_;
#ifdef _WIN32
        std::mutex SockMutex_;
        std::mutex SendMutex_;
        SOCKET ListenSock_ = INVALID_SOCKET;
        SOCKET ClientSock_ = INVALID_SOCKET;
        std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> SharedEncCtx_{
            nullptr, EVP_CIPHER_CTX_free};
        std::vector<std::uint8_t> SharedWireBuf_;
        std::uint64_t SharedSendCounter_ = 0;
        std::unique_ptr<WgcCapture> NativeCapture_;
#endif
        GstElement* Pipeline_ = nullptr;
        GstElement* Encoder_ = nullptr;
        GstElement* Sink_ = nullptr;
        std::mutex ForceKeyMutex_;
        std::atomic<unsigned> TargetBitrateKbps_{24000u};
        std::atomic<unsigned> CurrentBitrateKbps_{24000u};
        std::atomic_bool AudioEnabled_{true};
        std::atomic_bool Stopping_{false};
        std::atomic_bool Connected_{false};
        std::atomic_bool Failed_{false};
        std::atomic<std::uint64_t> Frames_{0};
        std::atomic<std::uint64_t> BytesSent_{0};
        std::thread Worker_;
        std::thread InputThread_;
        std::thread AudioThread_;
    };

    MobileDirectHost::MobileDirectHost(MobileDirectOptions Config)
        : State_(std::make_shared<Impl>(std::move(Config)))
    {
        try
        {
            State_->Start();
        }
        catch (...)
        {
            State_->Close();
            throw;
        }
    }

    MobileDirectHost::~MobileDirectHost()
    {
        if (State_)
            State_->Close();
    }

    auto MobileDirectHost::Port() const noexcept -> std::uint16_t { return State_->Port_; }
    auto MobileDirectHost::UdpPort() const noexcept -> std::uint16_t { return State_->UdpPort_; }
    auto MobileDirectHost::KeyBase64() const -> std::string { return State_->KeyB64_; }
    auto MobileDirectHost::Connected() const noexcept -> bool { return State_->Connected_.load(); }
    auto MobileDirectHost::Failed() const noexcept -> bool { return State_->Failed_.load(); }
    auto MobileDirectHost::Frames() const noexcept -> std::uint64_t { return State_->Frames_.load(); }
    auto MobileDirectHost::BytesSent() const noexcept -> std::uint64_t { return State_->BytesSent_.load(); }
    auto MobileDirectHost::BackendName() const -> std::string { return State_->Backend_; }
    auto MobileDirectHost::CodecName() const -> std::string { return State_->Codec_; }
    auto MobileDirectHost::IsHdr10() const noexcept -> bool { return State_->ActiveHdr10_; }
    void MobileDirectHost::SetBitrateKbps(unsigned Kbps) { State_->SetBitrateKbps(Kbps); }
    void MobileDirectHost::ForceKeyframe() { State_->ForceKeyframe(); }
    void MobileDirectHost::SwitchMonitor(std::uintptr_t Monitor, unsigned Width, unsigned Height,
        unsigned DisplayId)
    {
        State_->SwitchMonitor(Monitor, Width, Height, DisplayId);
    }
    void MobileDirectHost::Close() { State_->Close(); }

} // namespace lr::media
