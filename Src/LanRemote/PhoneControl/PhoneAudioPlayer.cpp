#include "PhoneWire.hpp"

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace lr::phone::detail
{
    namespace
    {
        using Microsoft::WRL::ComPtr;
        constexpr std::size_t MaxRingBytes = 48000u * 4u * 65u / 1000u; // 65ms cap -> stays locked to video!
    } // namespace

    /** @brief 原生 Windows WASAPI 低延迟 48kHz 立体声播放引擎（零第三方依赖、自动重采样、65ms 防漂移环）。 */
    class PhoneAudioPlayer
    {
    public:
        PhoneAudioPlayer() = default;

        ~PhoneAudioPlayer()
        {
            Stop();
        }

        auto PushPcm(std::uint16_t SampleRate, std::uint8_t Channels, std::span<const std::uint8_t> Pcm16)
            -> void
        {
            if (Muted_.load(std::memory_order_acquire) || Pcm16.empty() || SampleRate < 8000 || Channels == 0)
            {
                return;
            }
            if (SampleRate != 48000 || Channels != 2)
            {
                return;
            }
            EnsureStarted();
            std::scoped_lock Lock(BufMtx_);
            if (Ring_.size() + Pcm16.size() > MaxRingBytes)
            {
                const std::size_t Excess = (Ring_.size() + Pcm16.size()) - (MaxRingBytes / 2u);
                const std::size_t Trim = std::min(Ring_.size(), (Excess + 3u) & ~std::size_t{3u});
                Ring_.erase(Ring_.begin(), Ring_.begin() + static_cast<std::ptrdiff_t>(Trim));
            }
            Ring_.insert(Ring_.end(), Pcm16.begin(), Pcm16.end());
        }

        auto SetMuted(bool Muted)
            -> void
        {
            Muted_.store(Muted, std::memory_order_release);
            if (Muted)
            {
                std::scoped_lock Lock(BufMtx_);
                Ring_.clear();
            }
        }

        auto Stop()
            -> void
        {
            Stopping_.store(true, std::memory_order_release);
            if (WakeEvent_)
            {
                SetEvent(WakeEvent_);
            }
            if (Thread_.joinable())
            {
                Thread_.join();
            }
            if (WakeEvent_)
            {
                CloseHandle(WakeEvent_);
                WakeEvent_ = nullptr;
            }
            std::scoped_lock Lock(BufMtx_);
            Ring_.clear();
            Started_.store(false, std::memory_order_release);
        }

    private:
        auto EnsureStarted()
            -> void
        {
            if (Started_.load(std::memory_order_acquire))
            {
                return;
            }
            std::scoped_lock Lock(StartMtx_);
            if (Started_.load(std::memory_order_relaxed))
            {
                return;
            }
            Stopping_.store(false, std::memory_order_release);
            WakeEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            Thread_ = std::thread([this] { RunWasapiLoop(); });
            Started_.store(true, std::memory_order_release);
        }

        auto RunWasapiLoop()
            -> void
        {
            (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
            const HRESULT CoHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            struct CoGuard { bool Need; ~CoGuard() { if (Need) CoUninitialize(); } } Guard{SUCCEEDED(CoHr)};

            while (!Stopping_.load(std::memory_order_acquire))
            {
                ComPtr<IMMDeviceEnumerator> Enumerator;
                if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                        IID_PPV_ARGS(Enumerator.GetAddressOf()))))
                {
                    Sleep(300);
                    continue;
                }
                ComPtr<IMMDevice> Device;
                if (FAILED(Enumerator->GetDefaultAudioEndpoint(eRender, eConsole, Device.GetAddressOf())))
                {
                    Sleep(300);
                    continue;
                }
                ComPtr<IAudioClient> Client;
                if (FAILED(Device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                        reinterpret_cast<void**>(Client.GetAddressOf()))))
                {
                    Sleep(300);
                    continue;
                }

                WAVEFORMATEX Wfx{};
                Wfx.wFormatTag = WAVE_FORMAT_PCM;
                Wfx.nChannels = 2;
                Wfx.nSamplesPerSec = 48000;
                Wfx.wBitsPerSample = 16;
                Wfx.nBlockAlign = 4;
                Wfx.nAvgBytesPerSec = 48000 * 4;

                const DWORD Flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK
                    | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
                    | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
                if (FAILED(Client->Initialize(AUDCLNT_SHAREMODE_SHARED, Flags,
                        200000 /* 20ms */, 0, &Wfx, nullptr)))
                {
                    Sleep(300);
                    continue;
                }
                if (FAILED(Client->SetEventHandle(WakeEvent_)))
                {
                    Sleep(300);
                    continue;
                }
                UINT32 BufferFrames = 0;
                if (FAILED(Client->GetBufferSize(&BufferFrames)) || BufferFrames == 0)
                {
                    Sleep(300);
                    continue;
                }
                ComPtr<IAudioRenderClient> Render;
                if (FAILED(Client->GetService(IID_PPV_ARGS(Render.GetAddressOf()))))
                {
                    Sleep(300);
                    continue;
                }
                if (FAILED(Client->Start()))
                {
                    Sleep(300);
                    continue;
                }

                while (!Stopping_.load(std::memory_order_acquire))
                {
                    const DWORD Wait = WaitForSingleObject(WakeEvent_, 40);
                    if (Stopping_.load(std::memory_order_acquire)) break;
                    if (Wait != WAIT_OBJECT_0 && Wait != WAIT_TIMEOUT) break;

                    UINT32 Padding = 0;
                    const HRESULT PadHr = Client->GetCurrentPadding(&Padding);
                    if (FAILED(PadHr)) break;
                    if (Padding >= BufferFrames) continue;
                    const UINT32 AvailFrames = BufferFrames - Padding;
                    const std::size_t NeedBytes = static_cast<std::size_t>(AvailFrames) * 4u;

                    BYTE* Dst = nullptr;
                    if (FAILED(Render->GetBuffer(AvailFrames, &Dst)) || !Dst) break;

                    std::size_t Copied = 0;
                    if (!Muted_.load(std::memory_order_acquire))
                    {
                        std::scoped_lock Lock(BufMtx_);
                        Copied = std::min(NeedBytes, Ring_.size()) & ~std::size_t{3u};
                        if (Copied > 0)
                        {
                            for (std::size_t i = 0; i < Copied; ++i)
                            {
                                Dst[i] = Ring_[i];
                            }
                            Ring_.erase(Ring_.begin(), Ring_.begin() + static_cast<std::ptrdiff_t>(Copied));
                        }
                    }
                    if (Copied == 0)
                    {
                        (void)Render->ReleaseBuffer(AvailFrames, AUDCLNT_BUFFERFLAGS_SILENT);
                    }
                    else
                    {
                        if (Copied < NeedBytes)
                        {
                            std::memset(Dst + Copied, 0, NeedBytes - Copied);
                        }
                        (void)Render->ReleaseBuffer(AvailFrames, 0);
                    }
                }
                (void)Client->Stop();
            }
        }

        std::mutex StartMtx_;
        std::atomic_bool Started_{false};
        std::atomic_bool Stopping_{false};
        std::atomic_bool Muted_{false};
        HANDLE WakeEvent_ = nullptr;
        std::thread Thread_;
        std::mutex BufMtx_;
        std::deque<std::uint8_t> Ring_;
    };

    auto CreatePhoneAudioPlayer()
        -> std::shared_ptr<PhoneAudioPlayer>
    {
        return std::make_shared<PhoneAudioPlayer>();
    }

    auto PushPhoneAudioPcm(const std::shared_ptr<PhoneAudioPlayer>& Player, std::uint16_t SampleRate,
        std::uint8_t Channels, std::span<const std::uint8_t> Pcm16)
        -> void
    {
        if (Player) Player->PushPcm(SampleRate, Channels, Pcm16);
    }

    auto SetPhoneAudioMuted(const std::shared_ptr<PhoneAudioPlayer>& Player, bool Muted)
        -> void
    {
        if (Player) Player->SetMuted(Muted);
    }

    auto StopPhoneAudioPlayer(const std::shared_ptr<PhoneAudioPlayer>& Player)
        -> void
    {
        if (Player) Player->Stop();
    }
} // namespace lr::phone::detail
