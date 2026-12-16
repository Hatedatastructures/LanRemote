/** @file
 * @brief 在从未显示的窗口内呈现合成纹理，覆盖重复重置、换源和客户区缩放。
 */
#include <LanRemote/Media/Detail/D3d11Memory.hpp>
#include <LanRemote/Media/Detail/DirectBuffer.hpp>
#include <LanRemote/Media/Detail/DxgiSurface.hpp>
#include <LanRemote/Media/Detail/EncoderControl.hpp>
#include <LanRemote/Media/Detail/GstHelpers.hpp>

#include <gst/app/gstappsink.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{
    using namespace lr::media::detail;

    /** @brief 不接触桌面。对同一块带行对齐的合成纹理连续写入并逐行读回，检查交还所有权后的可见性。 */
    auto CheckTextureWrites(GstD3D11Device* Device) -> void
    {
        auto Cpu = BufferPtr(gst_buffer_new_allocate(nullptr, 64, nullptr));
        bool Called = false;
        const auto Reject = [&](ID3D11Texture2D*, UINT) noexcept { Called = true; };
        if (!Cpu || WriteTexture(nullptr, Reject) ||
            WriteTexture(gst_buffer_peek_memory(Cpu.get(), 0), Reject) || Called)
            throw std::runtime_error("accepted a non-texture destination");
        std::mt19937 Random(0x4c524443);
        auto* Context = gst_d3d11_device_get_device_context_handle(Device);
        for (unsigned Width : {1u, 17u, 32u, 63u, 64u, 127u, 256u, 719u})
        {
            D3D11_TEXTURE2D_DESC Desc{};
            Desc.Width = Width;
            Desc.Height = 5u + Random() % 97u;
            Desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            Desc.SampleDesc.Count = Desc.ArraySize = Desc.MipLevels = 1;
            Desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            BufferPtr Owner(gst_buffer_new());
            auto* Memory = gst_d3d11_allocator_alloc(nullptr, Device, &Desc);
            if (!Memory)
                throw std::runtime_error("could not allocate test texture");
            gst_buffer_append_memory(Owner.get(), Memory);
            const auto Bytes = 4u * Width;
            std::vector<std::uint8_t> Expected(Bytes * Desc.Height);
            for (unsigned Repeat = 0; Repeat < 8; ++Repeat)
            {
                for (auto& Byte : Expected)
                    Byte = static_cast<std::uint8_t>(Random());
                if (!WriteTexture(Memory, [&](ID3D11Texture2D* Texture, UINT Subresource) noexcept
                    { Context->UpdateSubresource(Texture, Subresource, nullptr, Expected.data(), Bytes, 0); }))
                    throw std::runtime_error("D3D11 write failed");
                GstMapInfo Read{};
                if (!gst_memory_map(Memory, &Read, GST_MAP_READ))
                    throw std::runtime_error("D3D11 readback failed");
                guint Stride = 0;
                bool Match = gst_d3d11_memory_get_resource_stride(GST_D3D11_MEMORY_CAST(Memory), &Stride) &&
                    Stride >= Bytes && Read.size >= (Desc.Height - 1u) * Stride + Bytes;
                for (unsigned Y = 0; Match && Y < Desc.Height; ++Y)
                    Match = std::memcmp(Read.data + Y * Stride, Expected.data() + Y * Bytes, Bytes) == 0;
                gst_memory_unmap(Memory, &Read);
                if (!Match)
                    throw std::runtime_error("D3D11 wrote stale or misaligned rows");
            }
        }
    }

    /** @brief 两个同类型元素分别充当呈现端和上游。用真实总线消息检查本地呈现错误的归属。 */
    auto CheckPresentationFailures(HWND Window) -> void
    {
        const auto Sink = Object(gst_bin_new("display"));
        const auto Upstream = Object(gst_bin_new("decode"));
        if (!Sink || !Upstream)
            throw std::runtime_error("could not create test bins");
        for (unsigned Mask = 0; Mask < 128; ++Mask)
        {
            lr::media::Options Config{};
            Config.Sending = (Mask & 1) != 0;
            Config.VideoWindow = (Mask & 2) ? Window : nullptr;
            auto* Source = (Mask & 4) ? Sink.get() : Upstream.get();
            auto* Display = (Mask & 8) ? Sink.get() : nullptr;
            if (Mask & 16)
                Config.Ice.TurnUri = "turn:localhost";
            Config.Video.Codec = (Mask & 32) ? lr::VideoCodec::Av1 : lr::VideoCodec::H264;
            const auto* Debug = (Mask & 64) ? "Failed to open session" : "test failure";
            const auto Code = static_cast<int>(Mask + 1);
            auto* Error = g_error_new_literal(g_quark_from_static_string("fixture"), Code, "test-only");
            MessagePtr Message(gst_message_new_error(GST_OBJECT(Source), Error, Debug));
            g_error_free(Error);
            const auto Result = ParsePipelineErrorMessage(Message.get(), Config, Display);
            const bool Local = (Mask & 15) == 14;
            if (Result.PresentationFailure != Local || Result.Av1OpenFailure != ((Mask & 97) == 97) ||
                Result.Message.starts_with("local video presentation failed") != Local ||
                (Local && Result.Message != "local video presentation failed [GstBin:fixture:" +
                        std::to_string(Code) + "]") ||
                ((Local || (Mask & 16)) && Result.Message.find("test-only") != std::string::npos))
                throw std::runtime_error("wrong error classification for case " + std::to_string(Mask));
        }
    }

    auto CheckVideoClock()
        -> void
    {
        for (auto Codec : {lr::VideoCodec::H264, lr::VideoCodec::Hevc, lr::VideoCodec::Av1})
            for (auto Color : {lr::VideoColor::Sdr, lr::VideoColor::Hdr10, lr::VideoColor::Automatic})
                for (unsigned Flags = 0; Flags < 4; ++Flags)
                {
                    auto Video = lr::AutomaticVideo;
                    Video.Codec = Codec;
                    Video.Color = Color;
                    Video.Software = (Flags & 1) != 0;
                    Video.Chroma = (Flags & 2) ? lr::VideoChroma::Yuv444 : lr::VideoChroma::Yuv420;
                    if (CanPrepareDevice(Video) != (Color == lr::VideoColor::Sdr && Flags == 0))
                        throw std::runtime_error("unintended hardware preparation");
                }
        using lr::MediaRoute;
        for (auto Route : {MediaRoute::Lan, MediaRoute::Internet, MediaRoute::TurnUdp, MediaRoute::TurnTls})
        {
            for (unsigned Flags = 0; Flags < 8; ++Flags)
            {
                lr::media::Options Options;
                Options.Ice.Route = Route;
                Options.Sending = (Flags & 1) != 0;
                Options.Audio = (Flags & 2) != 0;
                if (Flags & 4)
                    Options.DirectLanKey.emplace();
                if (SourcePacesVideo(Options) != (Route == MediaRoute::Lan && Flags == 1))
                    throw std::runtime_error("unintended WebRTC clock change");
            }
        }
    }

    /** @brief 整个 8 位分块计数范围。移动原始存储后，提交给解码器的正文必须保持不变。 */
    auto CheckDirectBuffer() -> void
    {
        std::mt19937 Random(0x4c524155);
        std::vector<std::vector<std::uint8_t>> Parts;
        if (DirectBuffer(Parts))
            throw std::runtime_error("empty video frame accepted");
        for (unsigned Count = 1; Count <= 255; ++Count)
        {
            Parts.resize(Count);
            std::vector<std::uint8_t> Expected;
            for (auto& Part : Parts)
            {
                const auto Size = Count == 2 ? 32000 : 1 + Random() % 256;
                Part.assign(DirectChunkHeaderSize, 0xff);
                for (unsigned I = 0; I < Size; ++I)
                {
                    const auto Value = static_cast<std::uint8_t>(Random());
                    Part.push_back(Value);
                    Expected.push_back(Value);
                }
            }
            auto Buffer = DirectBuffer(Parts);
            Parts[Random() % Count].resize(Random() % (DirectChunkHeaderSize + 1));
            if (DirectBuffer(Parts))
                throw std::runtime_error("empty chunk accepted");
            Parts.clear();
            std::vector<std::uint8_t> Actual(Expected.size());
            if (!Buffer || gst_buffer_get_size(Buffer.get()) != Expected.size() ||
                gst_buffer_extract(Buffer.get(), 0, Actual.data(), Actual.size()) != Actual.size() ||
                Actual != Expected)
                throw std::runtime_error("inconsistent DirectLan access unit");
        }
    }

    /** @brief 样本同时持有缓冲和格式。移动、交还和提前清空后，各对象仍只析构一次。 */
    auto CheckOwnership() -> void
    {
        for (unsigned Mask = 0; Mask < 256; ++Mask)
        {
            std::array<unsigned, 4> Released{};
            const auto Exercise = [&](auto& Owner, unsigned Index)
            {
                if (!Owner)
                    throw std::runtime_error("missing GStreamer fixture object");
                gst_mini_object_weak_ref(
                    GST_MINI_OBJECT_CAST(Owner.get()),
                    [](gpointer Data, GstMiniObject*) { ++*static_cast<unsigned*>(Data); }, &Released[Index]);
                auto Moved = std::move(Owner);
                if (Mask & (1u << Index))
                    Owner.reset(Moved.release());
                else
                    Owner.swap(Moved);
                if (Mask & (16u << Index))
                    Owner.reset();
            };
            {
                BufferPtr Buffer(gst_buffer_new());
                CapsPtr Caps(gst_caps_new_empty_simple("video/x-raw"));
                SamplePtr Sample(gst_sample_new(Buffer.get(), Caps.get(), nullptr, nullptr));
                MessagePtr Message(gst_message_new_eos(nullptr));
                Exercise(Buffer, 0);
                Exercise(Caps, 1);
                Exercise(Sample, 2);
                Exercise(Message, 3);
            }
            if (Released != std::array<unsigned, 4>{1, 1, 1, 1})
                throw std::runtime_error("a GStreamer object had an unexpected lifetime");
        }
    }

    auto Pattern(const char* Format, unsigned Width, unsigned Height) -> SamplePtr
    {
        const auto Pipeline = std::string("videotestsrc num-buffers=1 pattern=smpte ! ") +
            "video/x-raw,width=" + std::to_string(Width) + ",height=" + std::to_string(Height) +
            ",format=" + Format +
            " ! d3d11upload ! video/x-raw(memory:D3D11Memory) ! appsink name=screen sync=false";
        ElementPtr Source(gst_parse_launch(Pipeline.c_str(), nullptr));
        if (!Source || !GST_IS_BIN(Source.get()))
            throw std::runtime_error("missing video test source");
        ElementPtr Sink(gst_bin_get_by_name(GST_BIN(Source.get()), "screen"));
        if (!Sink)
            throw std::runtime_error("missing video sink");
        gst_element_set_state(Source.get(), GST_STATE_PLAYING);
        SamplePtr Sample(gst_app_sink_try_pull_sample(GST_APP_SINK(Sink.get()), 3 * GST_SECOND));
        gst_element_set_state(Source.get(), GST_STATE_NULL);
        if (!Sample)
            throw std::runtime_error("no D3D11 test frame");
        auto* Memory = gst_buffer_peek_memory(gst_sample_get_buffer(Sample.get()), 0);
        if (!Memory || !gst_is_d3d11_memory(Memory))
            throw std::runtime_error("expected a GPU texture");
        auto* Texture = GST_D3D11_MEMORY_CAST(Memory);
        D3D11_TEXTURE2D_DESC Description{};
        if (!gst_d3d11_memory_get_texture_desc(Texture, &Description) ||
            Description.Width < Width || Description.Height < Height ||
            Description.SampleDesc.Count != 1 || Description.Format == DXGI_FORMAT_UNKNOWN ||
            gst_d3d11_memory_get_subresource_index(Texture) >= Description.MipLevels * Description.ArraySize)
            throw std::runtime_error("invalid test chart texture descriptor");
        return Sample;
    }
} // namespace

int main()
try
{
    using namespace lr::media::detail;
    gst_init(nullptr, nullptr);
    CheckVideoClock();
    CheckDirectBuffer();
    std::cout << "255 direct video buffer layouts passed\n";
    CheckOwnership();
    std::cout << "256 GStreamer ownership permutations passed\n";
    GstObjectPtr<GstD3D11Device> Probe(gst_d3d11_device_new(0, 0));
    if (!Probe)
    {
        std::cout << "No D3D11 device\n";
        return 77;
    }
    CheckTextureWrites(Probe.get());
    std::cout << "64 D3D11 writes and full pixel readbacks passed\n";
    std::mt19937 Random(0x4c524758);
    for (const auto Mode : {SurfaceMode::Desktop, SurfaceMode::Phone})
    {
        const std::unique_ptr<HWND__, decltype(&DestroyWindow)> Window(
            CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"Test", WS_POPUP, 0, 0, 640, 360,
                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr),
            DestroyWindow);
        if (!Window || IsWindowVisible(Window.get()))
            throw std::runtime_error("no hidden window");
        if (Mode == SurfaceMode::Desktop)
        {
            CheckPresentationFailures(Window.get());
            std::cout << "128 local and upstream presentation error combinations passed\n";
        }
        DxgiSurface Surface(Window.get(), Mode);
        if (Surface.Present(nullptr))
            throw std::runtime_error("accepted an empty sample");
        for (const auto Format : {"NV12", "BGRA"})
        {
            // 0.6.22 的图表与解码尺寸、竖屏和标准横屏。重复使用同一个样本后再切换。
            constexpr std::array Sizes{std::pair{640u, 360u}, std::pair{3168u, 1440u},
                std::pair{1920u, 872u}, std::pair{720u, 1280u}};
            SamplePtr Sample;
            for (unsigned I = 0; I < 16; ++I)
            {
                if (I % 4 == 0)
                {
                    const auto [Width, Height] = Sizes[I / 4];
                    Sample = Pattern(Format, Width, Height);
                }
                if (I % 5 == 1)
                {
                    Surface.Reset();
                    Surface.Reset();
                }
                if (!SetWindowPos(Window.get(), nullptr, 0, 0, 128 + Random() % 768, 96 + Random() % 640,
                        SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE) ||
                    IsWindowVisible(Window.get()) || !Surface.Present(Sample.get()) ||
                    !Surface.Present(Sample.get()))
                    throw std::runtime_error(std::string(Format) + " presentation " + std::to_string(I));
                const auto* Memory = gst_buffer_peek_memory(gst_sample_get_buffer(Sample.get()), 0);
                if (GST_MEMORY_FLAG_IS_SET(Memory, GST_D3D11_MEMORY_TRANSFER_NEED_UPLOAD))
                    throw std::runtime_error("presented a stale GPU texture before upload");
            }
            std::cout << (Mode == SurfaceMode::Phone ? "Phone " : "Desktop ") << Format << " 32/32\n";
        }
    }
    return 0;
}
catch (const std::exception& Error)
{
    std::cerr << Error.what() << '\n';
    return 1;
}
