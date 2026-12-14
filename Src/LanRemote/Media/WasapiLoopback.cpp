#include "MobileDirectState.hpp"
#include <LanRemote/Core/Detail/ImaAdpcm.hpp>

#ifdef _WIN32
#include <audioclient.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <thread>
#include <utility>
#include <vector>

namespace lr::media
{
    namespace
    {
        [[nodiscard]] auto FloatToS16(float Sample) noexcept
            -> std::int16_t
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

        auto AppendStereoS16(const BYTE* Data, UINT32 NumFrames, DWORD Flags,
            const WAVEFORMATEX* Format, AudioResampleState& Resample,
            std::vector<std::int16_t>& OutStereo48k)
            -> void
        {
            if (!NumFrames || !Format || Format->nChannels == 0 || Format->nSamplesPerSec == 0)
            {
                return;
            }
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
                IsFloat =
                    (Ext->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT && Format->wBitsPerSample == 32);
                IsPcm16 = (Ext->SubFormat == KSDATAFORMAT_SUBTYPE_PCM && Format->wBitsPerSample == 16);
            }
            if (!IsFloat && !IsPcm16)
            {
                return;
            }

            const auto ReadStereo = [&](UINT32 FrameIdx) -> std::pair<std::int16_t, std::int16_t>
            {
                if ((Flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || !Data)
                {
                    return {0, 0};
                }
                if (IsFloat)
                {
                    const auto* F =
                        reinterpret_cast<const float*>(Data) + static_cast<std::size_t>(FrameIdx) * Channels;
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
                const auto* S = reinterpret_cast<const std::int16_t*>(Data) +
                    static_cast<std::size_t>(FrameIdx) * Channels;
                const std::int16_t L = S[0];
                const std::int16_t R = Channels > 1 ? S[1] : L;
                return {L, R};
            };

            if (SrcRate == detail::AudioTargetRate)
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
            const double Step =
                static_cast<double>(SrcRate) / static_cast<double>(detail::AudioTargetRate);
            double Pos = Resample.Phase;
            while (Pos < static_cast<double>(NumFrames))
            {
                std::int16_t L0 = 0;
                std::int16_t R0 = 0;
                std::int16_t L1 = 0;
                std::int16_t R1 = 0;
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
    } // namespace

    auto MobileDirectHost::Impl::SleepInterruptible(int TotalMs) const
        -> void
    {
        for (int Elapsed = 0; Elapsed < TotalMs && !Stopping_.load() && !Failed_.load(); Elapsed += 25)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(std::min(25, TotalMs - Elapsed)));
        }
    }

    // 原生 Windows WASAPI Loopback 10ms 零编码延迟音频采集线程：自动适配默认播放设备切换。
    auto MobileDirectHost::Impl::RunAudioLoop(SOCKET Sock)
        -> void
    {
        const detail::ScopedMmcssPriority ThreadGuard(
            L"Pro Audio", nullptr, false, THREAD_PRIORITY_HIGHEST);
        const HRESULT ComHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool ComOwned = SUCCEEDED(ComHr);
        struct ComGuard
        {
            bool Owned;

            ~ComGuard()
            {
                if (Owned)
                {
                    CoUninitialize();
                }
            }
        } Cleanup{ComOwned};

        std::vector<std::int16_t> PcmBuffer;
        PcmBuffer.reserve(detail::AudioChunkFrames * 8u);
        std::vector<std::uint8_t> AdpcmBuf;
        AdpcmBuf.reserve(6 + detail::AudioChunkFrames);
        lr::detail::ImaAdpcmChannel AdpcmLeft{};
        lr::detail::ImaAdpcmChannel AdpcmRight{};
        const std::uint8_t AudioHeader[1] = {detail::MsgAudioAdpcm};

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
            if (FAILED(Enumerator->GetDefaultAudioEndpoint(eRender, eConsole, Device.GetAddressOf())) ||
                !Device)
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
                    {
                        CoTaskMemFree(Ptr);
                    }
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
                {
                    break;
                }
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
                    {
                        break;
                    }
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

                    constexpr std::size_t ChunkSamples = detail::AudioChunkFrames * 2u;
                    std::size_t Consumed = 0;
                    while (PcmBuffer.size() - Consumed >= ChunkSamples && !Stopping_.load() &&
                        !Failed_.load())
                    {
                        lr::detail::EncodeStereoImaBlock(PcmBuffer.data() + Consumed,
                            detail::AudioChunkFrames, AdpcmLeft, AdpcmRight, AdpcmBuf);
                        if (UdpClientActive_.load(std::memory_order_acquire))
                        {
                            SendUdpControlOrAudio(detail::UdpKindAudioAdpcm, AdpcmBuf);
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
                    {
                        break;
                    }
                }
                if (FAILED(Hr))
                {
                    break;
                }
            }
            Client->Stop();
            if (!Stopping_.load() && !Failed_.load())
            {
                // 默认播放设备变更（如插拔耳机）后自动无缝重连新设备
                SleepInterruptible(250);
            }
        }
    }
} // namespace lr::media
#endif
