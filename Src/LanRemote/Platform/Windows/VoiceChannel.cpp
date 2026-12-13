#include <LanRemote/Platform/Windows/VoiceChannel.hpp>
#include <LanRemote/Platform/Windows/System.hpp>

#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <propsys.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ksmedia.h>
#include <propvarutil.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace lr::windows
{
    namespace
    {
        using Microsoft::WRL::ComPtr;

        constexpr unsigned VoiceSampleRate = 48000u;
        constexpr std::size_t VoiceChunkSamples = 480u; // 10ms @ 48kHz mono -> 3B header + 240B = 243B

        constexpr std::array<int, 16> ImaIndexTable{-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};
        constexpr std::array<int, 89> ImaStepTable{
            7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66,
            73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449,
            494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272,
            2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
            11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};

        struct ImaMonoState
        {
            int Predictor = 0;
            int Index = 0;

            auto Encode(int Sample) noexcept -> std::uint8_t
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

            auto Decode(std::uint8_t Code) noexcept -> std::int16_t
            {
                const int Step = ImaStepTable[static_cast<std::size_t>(Index)];
                int Delta = Step >> 3;
                if (Code & 4)
                    Delta += Step;
                if (Code & 2)
                    Delta += Step >> 1;
                if (Code & 1)
                    Delta += Step >> 2;
                Predictor = std::clamp(Predictor + ((Code & 8) ? -Delta : Delta), -32768, 32767);
                Index = std::clamp(Index + ImaIndexTable[Code & 0x0Fu], 0, 88);
                return static_cast<std::int16_t>(Predictor);
            }
        };

        auto EncodeMonoImaBlock(const std::int16_t* Samples, std::size_t Count, ImaMonoState& State)
            -> std::vector<std::uint8_t>
        {
            if (Count == 0)
                return {};
            const std::size_t Rem = Count - 1;
            std::vector<std::uint8_t> Out(3 + (Rem + 1) / 2, 0);
            State.Predictor = Samples[0];
            Out[0] = static_cast<std::uint8_t>(State.Predictor & 0xFF);
            Out[1] = static_cast<std::uint8_t>((State.Predictor >> 8) & 0xFF);
            Out[2] = static_cast<std::uint8_t>(State.Index);
            for (std::size_t I = 0; I < Rem; ++I)
            {
                const std::uint8_t Nib = State.Encode(Samples[1 + I]);
                if ((I & 1u) == 0)
                    Out[3 + I / 2] = static_cast<std::uint8_t>(Nib & 0x0Fu);
                else
                    Out[3 + I / 2] |= static_cast<std::uint8_t>((Nib & 0x0Fu) << 4);
            }
            return Out;
        }

        auto DecodeMonoImaBlock(std::span<const std::uint8_t> In, std::vector<std::int16_t>& Out) -> bool
        {
            if (In.size() < 4 || In.size() > 2048)
                return false;
            ImaMonoState State{};
            State.Predictor = static_cast<std::int16_t>(std::uint16_t{In[0]} | (std::uint16_t{In[1]} << 8));
            State.Index = std::clamp<int>(In[2], 0, 88);
            const std::size_t ByteCount = In.size() - 3;
            Out.clear();
            Out.reserve(1 + ByteCount * 2);
            Out.push_back(static_cast<std::int16_t>(State.Predictor));
            for (std::size_t I = 0; I < ByteCount; ++I)
            {
                const std::uint8_t Packed = In[3 + I];
                Out.push_back(State.Decode(static_cast<std::uint8_t>(Packed & 0x0Fu)));
                Out.push_back(State.Decode(static_cast<std::uint8_t>((Packed >> 4) & 0x0Fu)));
            }
            if (Out.size() > VoiceChunkSamples)
                Out.resize(VoiceChunkSamples);
            return true;
        }

        auto IsFloatFormat(const WAVEFORMATEX* Format) noexcept -> bool
        {
            if (!Format)
                return false;
            if (Format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT)
                return true;
            if (Format->wFormatTag == WAVE_FORMAT_EXTENSIBLE && Format->cbSize >= 22)
            {
                const auto* Ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(Format);
                return IsEqualGUID(Ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != FALSE;
            }
            return false;
        }

        auto ReadDeviceFriendlyName(IMMDevice* Device) -> std::string
        {
            if (!Device)
                return {};
            ComPtr<IPropertyStore> Props;
            if (FAILED(Device->OpenPropertyStore(STGM_READ, Props.GetAddressOf())) || !Props)
                return {};
            PROPVARIANT Val;
            PropVariantInit(&Val);
            std::string Name;
            if (SUCCEEDED(Props->GetValue(PKEY_Device_FriendlyName, &Val)) && Val.vt == VT_LPWSTR &&
                Val.pwszVal)
            {
                Name = Utf8(Val.pwszVal);
            }
            PropVariantClear(&Val);
            return Name;
        }

        auto ContainsCaseInsensitive(std::string_view Haystack, std::string_view Needle) -> bool
        {
            if (Needle.empty() || Haystack.size() < Needle.size())
                return false;
            for (std::size_t I = 0; I + Needle.size() <= Haystack.size(); ++I)
            {
                bool Match = true;
                for (std::size_t J = 0; J < Needle.size(); ++J)
                {
                    const char A = static_cast<char>(std::tolower(static_cast<unsigned char>(Haystack[I + J])));
                    const char B = static_cast<char>(std::tolower(static_cast<unsigned char>(Needle[J])));
                    if (A != B)
                    {
                        Match = false;
                        break;
                    }
                }
                if (Match)
                    return true;
            }
            return false;
        }

        auto SelectBestVoiceOutputDevice(IMMDeviceEnumerator* Enumerator, VoiceOutputInfo& OutInfo)
            -> ComPtr<IMMDevice>
        {
            OutInfo = {};
            ComPtr<IMMDeviceCollection> Collection;
            if (SUCCEEDED(Enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, Collection.GetAddressOf())) &&
                Collection)
            {
                UINT Count = 0;
                if (SUCCEEDED(Collection->GetCount(&Count)))
                {
                    // 优先选择系统已安装的虚拟麦克风桥接渲染端（注入后对端麦克风节点直接收声）
                    constexpr std::array<std::string_view, 7> PreferredVirtualNames{
                        "cable input", "vb-audio", "gameviewer", "nevaudio", "virtual audio",
                        "voicemeeter input", "steam streaming"};
                    for (const auto& Keyword : PreferredVirtualNames)
                    {
                        for (UINT I = 0; I < Count; ++I)
                        {
                            ComPtr<IMMDevice> Dev;
                            if (FAILED(Collection->Item(I, Dev.GetAddressOf())) || !Dev)
                                continue;
                            const auto Name = ReadDeviceFriendlyName(Dev.Get());
                            if (ContainsCaseInsensitive(Name, Keyword))
                            {
                                OutInfo.DeviceName = Name;
                                OutInfo.IsVirtualCable = true;
                                return Dev;
                            }
                        }
                    }
                }
            }
            ComPtr<IMMDevice> DefaultDev;
            if (SUCCEEDED(Enumerator->GetDefaultAudioEndpoint(eRender, eCommunications, DefaultDev.GetAddressOf())) &&
                DefaultDev)
            {
                OutInfo.DeviceName = ReadDeviceFriendlyName(DefaultDev.Get());
                OutInfo.IsVirtualCable = false;
                return DefaultDev;
            }
            if (SUCCEEDED(Enumerator->GetDefaultAudioEndpoint(eRender, eConsole, DefaultDev.GetAddressOf())) &&
                DefaultDev)
            {
                OutInfo.DeviceName = ReadDeviceFriendlyName(DefaultDev.Get());
                OutInfo.IsVirtualCable = false;
                return DefaultDev;
            }
            return nullptr;
        }

    } // namespace

    struct VoiceMicSender::Impl
    {
        explicit Impl(FrameCallback Callback) : OnFrame_(std::move(Callback))
        {
            Worker_ = std::thread([this] { Run(); });
        }

        ~Impl()
        {
            Close();
        }

        void Close()
        {
            Stopping_.store(true, std::memory_order_release);
            if (Worker_.joinable())
                Worker_.join();
        }

        void Run()
        {
            const HRESULT ComHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            const bool ComOwned = SUCCEEDED(ComHr);
            struct ComGuard
            {
                bool Owned;
                ~ComGuard() { if (Owned) CoUninitialize(); }
            } Guard{ComOwned};

            std::vector<std::int16_t> MonoBuf;
            MonoBuf.reserve(VoiceChunkSamples * 4);
            ImaMonoState Ima{};

            while (!Stopping_.load(std::memory_order_acquire))
            {
                ComPtr<IMMDeviceEnumerator> Enumerator;
                if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                        IID_PPV_ARGS(Enumerator.GetAddressOf()))))
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(400));
                    continue;
                }
                ComPtr<IMMDevice> Device;
                if (FAILED(Enumerator->GetDefaultAudioEndpoint(eCapture, eCommunications, Device.GetAddressOf())) &&
                    FAILED(Enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, Device.GetAddressOf())))
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(800));
                    continue;
                }
                ComPtr<IAudioClient> Client;
                if (FAILED(Device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                        reinterpret_cast<void**>(Client.GetAddressOf()))) || !Client)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(400));
                    continue;
                }
                WAVEFORMATEX* MixFormat = nullptr;
                if (FAILED(Client->GetMixFormat(&MixFormat)) || !MixFormat)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(400));
                    continue;
                }
                struct FmtGuard
                {
                    WAVEFORMATEX* Ptr;
                    ~FmtGuard() { if (Ptr) CoTaskMemFree(Ptr); }
                } FmtCleanup{MixFormat};

                constexpr REFERENCE_TIME BufferDuration = 200000; // 20ms
                if (FAILED(Client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, BufferDuration, 0, MixFormat, nullptr)))
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(400));
                    continue;
                }
                ComPtr<IAudioCaptureClient> Capture;
                if (FAILED(Client->GetService(IID_PPV_ARGS(Capture.GetAddressOf()))) || !Capture ||
                    FAILED(Client->Start()))
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(400));
                    continue;
                }

                const bool IsFloat = IsFloatFormat(MixFormat);
                const unsigned Channels = std::max<unsigned>(1u, MixFormat->nChannels);
                const unsigned SrcRate = std::max<unsigned>(8000u, MixFormat->nSamplesPerSec);
                const double Step = static_cast<double>(SrcRate) / static_cast<double>(VoiceSampleRate);
                double Pos = 0.0;
                MonoBuf.clear();

                while (!Stopping_.load(std::memory_order_acquire))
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
                    while (PacketLen > 0 && !Stopping_.load(std::memory_order_acquire))
                    {
                        BYTE* Data = nullptr;
                        UINT32 Frames = 0;
                        DWORD Flags = 0;
                        Hr = Capture->GetBuffer(&Data, &Frames, &Flags, nullptr, nullptr);
                        if (FAILED(Hr))
                            break;

                        if (!Muted_.load(std::memory_order_relaxed) &&
                            (Flags & AUDCLNT_BUFFERFLAGS_SILENT) == 0 && Data && Frames > 0)
                        {
                            const auto ReadMono = [&](UINT32 FrameIdx) -> float
                            {
                                float Sum = 0.f;
                                if (IsFloat)
                                {
                                    const auto* F = reinterpret_cast<const float*>(Data) + FrameIdx * Channels;
                                    for (unsigned C = 0; C < Channels; ++C)
                                        Sum += F[C];
                                }
                                else if (MixFormat->wBitsPerSample == 16)
                                {
                                    const auto* S = reinterpret_cast<const std::int16_t*>(Data) + FrameIdx * Channels;
                                    for (unsigned C = 0; C < Channels; ++C)
                                        Sum += static_cast<float>(S[C]) / 32768.f;
                                }
                                return Sum / static_cast<float>(Channels);
                            };
                            while (Pos < static_cast<double>(Frames))
                            {
                                const UINT32 Idx = static_cast<UINT32>(Pos);
                                const float Sample = std::clamp(ReadMono(Idx), -1.f, 1.f);
                                MonoBuf.push_back(static_cast<std::int16_t>(Sample * 32767.f));
                                Pos += Step;
                            }
                            Pos -= static_cast<double>(Frames);
                        }
                        else
                        {
                            Pos = 0.0;
                        }
                        Capture->ReleaseBuffer(Frames);

                        std::size_t Consumed = 0;
                        while (MonoBuf.size() - Consumed >= VoiceChunkSamples)
                        {
                            // 简单能量门限静音抑制（RMS < 120 静默不发包，省带宽降回声）
                            std::uint64_t Energy = 0;
                            for (std::size_t I = 0; I < VoiceChunkSamples; ++I)
                            {
                                const int S = MonoBuf[Consumed + I];
                                Energy += static_cast<std::uint64_t>(S * S);
                            }
                            if (Energy > VoiceChunkSamples * 100ull * 100ull && OnFrame_)
                            {
                                auto Encoded = EncodeMonoImaBlock(MonoBuf.data() + Consumed, VoiceChunkSamples, Ima);
                                OnFrame_(std::move(Encoded));
                            }
                            Consumed += VoiceChunkSamples;
                        }
                        if (Consumed > 0)
                        {
                            MonoBuf.erase(MonoBuf.begin(),
                                MonoBuf.begin() + static_cast<std::ptrdiff_t>(Consumed));
                        }
                        Hr = Capture->GetNextPacketSize(&PacketLen);
                        if (FAILED(Hr))
                            break;
                    }
                    if (FAILED(Hr))
                        break;
                }
                Client->Stop();
            }
        }

        FrameCallback OnFrame_;
        std::atomic_bool Muted_{false};
        std::atomic_bool Stopping_{false};
        std::thread Worker_;
    };

    VoiceMicSender::VoiceMicSender(FrameCallback OnEncodedFrame)
        : State_(std::make_unique<Impl>(std::move(OnEncodedFrame)))
    {
    }

    VoiceMicSender::~VoiceMicSender() = default;

    void VoiceMicSender::SetMuted(bool Muted) noexcept
    {
        if (State_)
            State_->Muted_.store(Muted, std::memory_order_relaxed);
    }

    auto VoiceMicSender::IsMuted() const noexcept -> bool
    {
        return State_ ? State_->Muted_.load(std::memory_order_relaxed) : true;
    }

    void VoiceMicSender::Close()
    {
        if (State_)
            State_->Close();
    }

    struct VoiceOutputRouter::Impl
    {
        Impl()
        {
            Worker_ = std::thread([this] { Run(); });
        }

        ~Impl()
        {
            Close();
        }

        void Push(std::span<const std::uint8_t> AdpcmFrame)
        {
            std::vector<std::int16_t> Decoded;
            if (!DecodeMonoImaBlock(AdpcmFrame, Decoded) || Decoded.empty())
                return;
            {
                std::scoped_lock Guard(QueueMutex_);
                // 控制低延迟抖动缓冲上限 <= 80ms（8 帧），超出时丢弃最旧帧保持语音实时性
                while (Queue_.size() >= 8)
                    Queue_.pop_front();
                Queue_.push_back(std::move(Decoded));
            }
            QueueCv_.notify_one();
        }

        void Close()
        {
            Stopping_.store(true, std::memory_order_release);
            QueueCv_.notify_all();
            if (Worker_.joinable())
                Worker_.join();
        }

        void WaitOrStop(std::chrono::milliseconds Duration)
        {
            std::unique_lock Lock(QueueMutex_);
            QueueCv_.wait_for(Lock, Duration, [this] { return Stopping_.load(std::memory_order_acquire); });
        }

        void Run()
        {
            const HRESULT ComHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            const bool ComOwned = SUCCEEDED(ComHr);
            struct ComGuard
            {
                bool Owned;
                ~ComGuard() { if (Owned) CoUninitialize(); }
            } Guard{ComOwned};

            while (!Stopping_.load(std::memory_order_acquire))
            {
                ComPtr<IMMDeviceEnumerator> Enumerator;
                if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                        IID_PPV_ARGS(Enumerator.GetAddressOf()))))
                {
                    WaitOrStop(std::chrono::milliseconds(500));
                    continue;
                }
                VoiceOutputInfo Info{};
                auto Device = SelectBestVoiceOutputDevice(Enumerator.Get(), Info);
                if (!Device)
                {
                    WaitOrStop(std::chrono::milliseconds(800));
                    continue;
                }
                {
                    std::scoped_lock GuardInfo(InfoMutex_);
                    ActiveInfo_ = Info;
                }

                ComPtr<IAudioClient> Client;
                if (FAILED(Device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                        reinterpret_cast<void**>(Client.GetAddressOf()))) || !Client)
                {
                    WaitOrStop(std::chrono::milliseconds(400));
                    continue;
                }
                WAVEFORMATEX* MixFormat = nullptr;
                if (FAILED(Client->GetMixFormat(&MixFormat)) || !MixFormat)
                {
                    WaitOrStop(std::chrono::milliseconds(400));
                    continue;
                }
                struct FmtGuard
                {
                    WAVEFORMATEX* Ptr;
                    ~FmtGuard() { if (Ptr) CoTaskMemFree(Ptr); }
                } FmtCleanup{MixFormat};

                constexpr REFERENCE_TIME BufferDuration = 400000; // 40ms
                if (FAILED(Client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, BufferDuration, 0, MixFormat, nullptr)))
                {
                    WaitOrStop(std::chrono::milliseconds(400));
                    continue;
                }
                UINT32 BufferFrames = 0;
                ComPtr<IAudioRenderClient> Render;
                if (FAILED(Client->GetBufferSize(&BufferFrames)) ||
                    FAILED(Client->GetService(IID_PPV_ARGS(Render.GetAddressOf()))) || !Render ||
                    FAILED(Client->Start()))
                {
                    WaitOrStop(std::chrono::milliseconds(400));
                    continue;
                }

                const bool IsFloat = IsFloatFormat(MixFormat);
                const bool IsS16 = !IsFloat && MixFormat->wBitsPerSample == 16;
                const unsigned Channels = std::max<unsigned>(1u, MixFormat->nChannels);
                const unsigned DstRate = std::max<unsigned>(8000u, MixFormat->nSamplesPerSec);
                const double Step = static_cast<double>(VoiceSampleRate) / static_cast<double>(DstRate);

                std::vector<std::int16_t> PendingChunk;
                UINT32 PendingOutOffset = 0;
                UINT32 PendingOutTotal = 0;

                while (!Stopping_.load(std::memory_order_acquire))
                {
                    if (PendingOutOffset >= PendingOutTotal)
                    {
                        std::unique_lock GuardQ(QueueMutex_);
                        QueueCv_.wait_for(GuardQ, std::chrono::milliseconds(50),
                            [this] { return Stopping_.load(std::memory_order_acquire) || !Queue_.empty(); });
                        if (Stopping_.load(std::memory_order_acquire))
                            break;
                        if (Queue_.empty())
                            continue;
                        PendingChunk = std::move(Queue_.front());
                        Queue_.pop_front();
                        PendingOutOffset = 0;
                        PendingOutTotal = static_cast<UINT32>(
                            std::ceil(static_cast<double>(PendingChunk.size()) / Step));
                        if (PendingChunk.empty() || PendingOutTotal == 0)
                            continue;
                    }

                    UINT32 Padding = 0;
                    if (FAILED(Client->GetCurrentPadding(&Padding)))
                        break;
                    const UINT32 FreeFrames = BufferFrames > Padding ? BufferFrames - Padding : 0;
                    const UINT32 Remain = PendingOutTotal - PendingOutOffset;
                    const UINT32 WriteFrames = std::min(Remain, FreeFrames);
                    if (WriteFrames == 0)
                    {
                        WaitOrStop(std::chrono::milliseconds(3));
                        continue;
                    }
                    BYTE* Data = nullptr;
                    if (FAILED(Render->GetBuffer(WriteFrames, &Data)) || !Data)
                        break;

                    DWORD Flags = 0;
                    if (IsFloat || IsS16)
                    {
                        for (UINT32 I = 0; I < WriteFrames; ++I)
                        {
                            const std::size_t SrcIdx = std::min<std::size_t>(
                                static_cast<std::size_t>(static_cast<double>(PendingOutOffset + I) * Step),
                                PendingChunk.size() - 1);
                            if (IsFloat)
                            {
                                const float SampleF = static_cast<float>(PendingChunk[SrcIdx]) / 32768.f;
                                auto* Dst = reinterpret_cast<float*>(Data) + I * Channels;
                                for (unsigned C = 0; C < Channels; ++C)
                                    Dst[C] = SampleF;
                            }
                            else
                            {
                                auto* Dst = reinterpret_cast<std::int16_t*>(Data) + I * Channels;
                                for (unsigned C = 0; C < Channels; ++C)
                                    Dst[C] = PendingChunk[SrcIdx];
                            }
                        }
                    }
                    else
                    {
                        Flags = AUDCLNT_BUFFERFLAGS_SILENT;
                    }
                    if (FAILED(Render->ReleaseBuffer(WriteFrames, Flags)))
                        break;
                    PendingOutOffset += WriteFrames;
                }
                Client->Stop();
            }
        }

        mutable std::mutex InfoMutex_;
        VoiceOutputInfo ActiveInfo_{};
        std::mutex QueueMutex_;
        std::condition_variable QueueCv_;
        std::deque<std::vector<std::int16_t>> Queue_;
        std::atomic_bool Stopping_{false};
        std::thread Worker_;
    };

    VoiceOutputRouter::VoiceOutputRouter() : State_(std::make_unique<Impl>()) {}
    VoiceOutputRouter::~VoiceOutputRouter() = default;

    void VoiceOutputRouter::PushEncodedFrame(std::span<const std::uint8_t> AdpcmFrame)
    {
        if (State_)
            State_->Push(AdpcmFrame);
    }

    auto VoiceOutputRouter::ActiveOutput() const -> VoiceOutputInfo
    {
        if (!State_)
            return {};
        std::scoped_lock Guard(State_->InfoMutex_);
        return State_->ActiveInfo_;
    }

    void VoiceOutputRouter::Close()
    {
        if (State_)
            State_->Close();
    }

} // namespace lr::windows
