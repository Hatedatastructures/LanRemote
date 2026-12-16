#include <audioclient.h>
#include <mmdeviceapi.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>

#include "PhonePcm.hpp"
#include "PhoneWire.hpp"

namespace lr::phone::detail
{
    using Microsoft::WRL::ComPtr;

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
            if (SampleRate != 48000 || Channels != 2 || Pcm16.empty() ||
                Muted_.load(std::memory_order_acquire) || !EnsureStarted())
                return;
            std::scoped_lock Lock(BufMtx_);
            if (!Muted_.load(std::memory_order_relaxed) && !Stopping_.load(std::memory_order_relaxed))
                Ring_.Push(Pcm16);
        }

        auto SetMuted(bool Muted) -> void
        {
            Muted_.store(Muted, std::memory_order_release);
            if (Muted)
            {
                std::scoped_lock Lock(BufMtx_);
                Ring_.Clear();
            }
        }

        auto Stop() -> void
        {
            std::scoped_lock StartLock(StartMtx_);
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
            Ring_.Clear();
            Started_.store(false, std::memory_order_release);
        }

    private:
        auto EnsureStarted() -> bool
        {
            if (Started_.load(std::memory_order_acquire))
                return true;
            std::scoped_lock Lock(StartMtx_);
            if (Started_.load(std::memory_order_relaxed))
                return true;
            WakeEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!WakeEvent_)
                return false;
            Stopping_.store(false, std::memory_order_release);
            Thread_ = std::thread([this] { RunWasapiLoop(); });
            Started_.store(true, std::memory_order_release);
            return true;
        }

        auto RunWasapiLoop() -> void
        {
            (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
            const HRESULT CoHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

            struct CoGuard
            {
                bool Need;

                ~CoGuard()
                {
                    if (Need)
                        CoUninitialize();
                }
            } Guard{SUCCEEDED(CoHr)};

            while (!Stopping_.load(std::memory_order_acquire))
            {
                ComPtr<IMMDeviceEnumerator> Enumerator;
                ComPtr<IMMDevice> Device;
                ComPtr<IAudioClient> Client;
                ComPtr<IAudioRenderClient> Render;
                UINT32 BufferFrames = 0;
                constexpr WAVEFORMATEX Format{WAVE_FORMAT_PCM, 2, 48000, 48000 * 4, 4, 16, 0};
                constexpr DWORD Flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                    AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
                if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                        IID_PPV_ARGS(Enumerator.GetAddressOf()))) ||
                    FAILED(Enumerator->GetDefaultAudioEndpoint(eRender, eConsole, Device.GetAddressOf())) ||
                    FAILED(Device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                        reinterpret_cast<void**>(Client.GetAddressOf()))) ||
                    FAILED(
                        Client->Initialize(AUDCLNT_SHAREMODE_SHARED, Flags, 200000, 0, &Format, nullptr)) ||
                    FAILED(Client->SetEventHandle(WakeEvent_)) ||
                    FAILED(Client->GetBufferSize(&BufferFrames)) || !BufferFrames ||
                    FAILED(Client->GetService(IID_PPV_ARGS(Render.GetAddressOf()))) ||
                    FAILED(Client->Start()))
                {
                    // 无设备时保持重试间隔，停止指令可以立即打断等待。
                    WaitForSingleObject(WakeEvent_, 300);
                    continue;
                }

                while (!Stopping_.load(std::memory_order_acquire))
                {
                    const DWORD Wait = WaitForSingleObject(WakeEvent_, 40);
                    if (Stopping_.load(std::memory_order_acquire))
                        break;
                    if (Wait != WAIT_OBJECT_0 && Wait != WAIT_TIMEOUT)
                        break;

                    UINT32 Padding = 0;
                    const HRESULT PadHr = Client->GetCurrentPadding(&Padding);
                    if (FAILED(PadHr))
                        break;
                    if (Padding >= BufferFrames)
                        continue;
                    const UINT32 AvailFrames = BufferFrames - Padding;
                    const std::size_t NeedBytes = static_cast<std::size_t>(AvailFrames) * 4u;

                    BYTE* Dst = nullptr;
                    if (FAILED(Render->GetBuffer(AvailFrames, &Dst)) || !Dst)
                        break;

                    std::size_t Copied = 0;
                    if (!Muted_.load(std::memory_order_acquire))
                    {
                        std::scoped_lock Lock(BufMtx_);
                        Copied = Ring_.Pop({Dst, NeedBytes});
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
        PhonePcm Ring_;
    };

    auto CreatePhoneAudioPlayer() -> std::shared_ptr<PhoneAudioPlayer>
    {
        return std::make_shared<PhoneAudioPlayer>();
    }

    auto PushPhoneAudioPcm(const std::shared_ptr<PhoneAudioPlayer>& Player, std::uint16_t SampleRate,
        std::uint8_t Channels, std::span<const std::uint8_t> Pcm16) -> void
    {
        if (Player)
            Player->PushPcm(SampleRate, Channels, Pcm16);
    }

    auto SetPhoneAudioMuted(const std::shared_ptr<PhoneAudioPlayer>& Player, bool Muted) -> void
    {
        if (Player)
            Player->SetMuted(Muted);
    }

    auto StopPhoneAudioPlayer(const std::shared_ptr<PhoneAudioPlayer>& Player) -> void
    {
        if (Player)
            Player->Stop();
    }
} // namespace lr::phone::detail
