#include <LanRemote/Media/DirectLan.hpp>

#ifdef _WIN32
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include <cstring>
#include <vector>

namespace lr::media
{
    struct DirectDxgiCursorCapture::CaptureState
    {
        explicit CaptureState(unsigned OutputIndex)
        {
            using Microsoft::WRL::ComPtr;
            D3D_FEATURE_LEVEL Level{};
            if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                    D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                    Device_.GetAddressOf(), &Level, Context_.GetAddressOf())))
            {
                return;
            }
            ComPtr<IDXGIDevice> DxgiDevice;
            if (FAILED(Device_.As(&DxgiDevice)))
            {
                return;
            }
            // 游戏重载抢占优先级，避免 DXGI 桌面复制被 3A 渲染队列饥饿。
            DxgiDevice->SetGPUThreadPriority(7);
            ComPtr<IDXGIAdapter> Adapter;
            ComPtr<IDXGIOutput> Output;
            ComPtr<IDXGIOutput1> Output1;
            if (FAILED(DxgiDevice->GetAdapter(Adapter.GetAddressOf())) ||
                FAILED(Adapter->EnumOutputs(OutputIndex, Output.GetAddressOf())) ||
                FAILED(Output.As(&Output1)))
            {
                return;
            }
            Output1->DuplicateOutput(Device_.Get(), Duplication_.GetAddressOf());
        }

        Microsoft::WRL::ComPtr<ID3D11Device> Device_;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> Context_;
        Microsoft::WRL::ComPtr<IDXGIOutputDuplication> Duplication_;
        std::vector<std::uint8_t> RawShape_;
        std::uint64_t LastHash_ = 0;
        bool LastVisible_ = false;
        bool HasLast_ = false;
    };

    DirectDxgiCursorCapture::DirectDxgiCursorCapture(unsigned OutputIndex)
        : State_(std::make_unique<CaptureState>(OutputIndex))
    {
    }

    DirectDxgiCursorCapture::~DirectDxgiCursorCapture() = default;

    auto DirectDxgiCursorCapture::Ready() const noexcept
        -> bool
    {
        return State_->Duplication_ != nullptr;
    }

    auto DirectDxgiCursorCapture::PollCursorShape(unsigned TimeoutMs)
        -> std::optional<CursorShapeMessage>
    {
        if (!State_->Duplication_)
        {
            return {};
        }
        DXGI_OUTDUPL_FRAME_INFO Info{};
        Microsoft::WRL::ComPtr<IDXGIResource> Resource;
        const HRESULT Hr = State_->Duplication_->AcquireNextFrame(TimeoutMs, &Info,
            Resource.GetAddressOf());
        if (FAILED(Hr))
        {
            if (Hr == DXGI_ERROR_ACCESS_LOST || Hr == DXGI_ERROR_INVALID_CALL)
            {
                State_->Duplication_.Reset();
            }
            return {};
        }
        struct FrameGuard
        {
            IDXGIOutputDuplication* Dup;
            ~FrameGuard()
            {
                Dup->ReleaseFrame();
            }
        } Guard{State_->Duplication_.Get()};

        const bool Visible = Info.PointerPosition.Visible != FALSE;
        if (Info.PointerShapeBufferSize > 0)
        {
            if (State_->RawShape_.size() < Info.PointerShapeBufferSize)
            {
                State_->RawShape_.resize(Info.PointerShapeBufferSize);
            }
            UINT Required = 0;
            DXGI_OUTDUPL_POINTER_SHAPE_INFO ShapeInfo{};
            if (SUCCEEDED(State_->Duplication_->GetFramePointerShape(Info.PointerShapeBufferSize,
                    State_->RawShape_.data(), &Required, &ShapeInfo)) &&
                ShapeInfo.Width > 0 && ShapeInfo.Width <= 256 && ShapeInfo.Height > 0)
            {
                CursorShapeMessage Message;
                Message.Visible = Visible;
                Message.Width = static_cast<std::uint16_t>(ShapeInfo.Width);
                Message.HotX = static_cast<std::uint16_t>(ShapeInfo.HotSpot.x);
                Message.HotY = static_cast<std::uint16_t>(ShapeInfo.HotSpot.y);
                if (ShapeInfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR ||
                    ShapeInfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR)
                {
                    const std::size_t RowBytes = std::size_t{Message.Width} * 4u;
                    if (ShapeInfo.Height > 256 || ShapeInfo.Pitch < RowBytes ||
                        std::size_t{ShapeInfo.Height} * ShapeInfo.Pitch > Required)
                    {
                        return {};
                    }
                    Message.Height = static_cast<std::uint16_t>(ShapeInfo.Height);
                    Message.BgraPixels.resize(std::size_t{Message.Width} * Message.Height * 4);
                    for (unsigned Y = 0; Y < Message.Height; ++Y)
                    {
                        const auto* SrcRow = State_->RawShape_.data() + std::size_t{Y} * ShapeInfo.Pitch;
                        auto* DstRow = Message.BgraPixels.data() + std::size_t{Y} * Message.Width * 4;
                        std::memcpy(DstRow, SrcRow, RowBytes);
                    }
                }
                else if (ShapeInfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME)
                {
                    const unsigned Height = ShapeInfo.Height / 2;
                    const std::size_t MaskRowBytes = (std::size_t{Message.Width} + 7u) / 8u;
                    if (Height == 0 || Height > 256 || ShapeInfo.Pitch < MaskRowBytes ||
                        std::size_t{Height} * 2u * ShapeInfo.Pitch > Required)
                    {
                        return {};
                    }
                    Message.Height = static_cast<std::uint16_t>(Height);
                    Message.BgraPixels.resize(std::size_t{Message.Width} * Message.Height * 4, 0);
                    for (unsigned Y = 0; Y < Height; ++Y)
                    {
                        const auto* AndRow = State_->RawShape_.data() + std::size_t{Y} * ShapeInfo.Pitch;
                        const auto* XorRow =
                            State_->RawShape_.data() + std::size_t{Y + Height} * ShapeInfo.Pitch;
                        for (unsigned X = 0; X < Message.Width; ++X)
                        {
                            const auto Bit = static_cast<std::uint8_t>(0x80u >> (X & 7u));
                            const bool AndBit = (AndRow[X >> 3] & Bit) != 0;
                            const bool XorBit = (XorRow[X >> 3] & Bit) != 0;
                            auto* Px = Message.BgraPixels.data() + (std::size_t{Y} * Message.Width + X) * 4;
                            if (!AndBit)
                            {
                                const std::uint8_t Color = XorBit ? 255u : 0u;
                                Px[0] = Color;
                                Px[1] = Color;
                                Px[2] = Color;
                                Px[3] = 255u;
                            }
                            else if (XorBit)
                            {
                                Px[0] = 255u;
                                Px[1] = 255u;
                                Px[2] = 255u;
                                Px[3] = 255u;
                            }
                        }
                    }
                }
                Message.ShapeHash = HashBytes64(Message.BgraPixels);
                if (!State_->HasLast_ || State_->LastHash_ != Message.ShapeHash ||
                    State_->LastVisible_ != Message.Visible)
                {
                    State_->HasLast_ = true;
                    State_->LastHash_ = Message.ShapeHash;
                    State_->LastVisible_ = Message.Visible;
                    return Message;
                }
            }
        }
        else if (State_->HasLast_ && State_->LastVisible_ != Visible)
        {
            State_->LastVisible_ = Visible;
            CursorShapeMessage Toggle;
            Toggle.Visible = Visible;
            Toggle.ShapeHash = State_->LastHash_;
            return Toggle;
        }
        return {};
    }

    auto SupportsLowLatencyDirectFlip() noexcept
        -> bool
    {
        Microsoft::WRL::ComPtr<IDXGIFactory5> Factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(Factory.GetAddressOf()))))
        {
            return false;
        }
        BOOL AllowTearing = FALSE;
        return SUCCEEDED(Factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &AllowTearing,
                   sizeof(AllowTearing))) &&
            AllowTearing != FALSE;
    }
} // namespace lr::media
#endif
