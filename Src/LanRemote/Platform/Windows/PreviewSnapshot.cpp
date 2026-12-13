#include "PreviewSnapshot.hpp"

#include <windows.h>
#include <shlobj.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <string>

namespace lr::windows
{
    namespace
    {
        using Microsoft::WRL::ComPtr;

        auto EpochNowMs() -> std::uint64_t
        {
            const auto Now = std::chrono::system_clock::now();
            return static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(Now.time_since_epoch()).count());
        }

        auto EncodeBgraToJpeg(std::span<const std::uint8_t> Bgra, UINT Width, UINT Height, float Quality) -> Bytes
        {
            const HRESULT CoStatus = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            const bool ShouldUninit = (CoStatus == S_OK || CoStatus == S_FALSE);
            struct CoGuard
            {
                bool Active;
                ~CoGuard()
                {
                    if (Active)
                        CoUninitialize();
                }
            } Guard{ShouldUninit};

            ComPtr<IWICImagingFactory> Factory;
            if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                    IID_PPV_ARGS(&Factory))))
            {
                return {};
            }
            ComPtr<IStream> Stream;
            if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &Stream)))
                return {};
            ComPtr<IWICBitmapEncoder> Encoder;
            if (FAILED(Factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &Encoder)))
                return {};
            if (FAILED(Encoder->Initialize(Stream.Get(), WICBitmapEncoderNoCache)))
                return {};
            ComPtr<IWICBitmapFrameEncode> Frame;
            ComPtr<IPropertyBag2> Options;
            if (FAILED(Encoder->CreateNewFrame(&Frame, &Options)))
                return {};

            PROPBAG2 Prop{};
            Prop.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
            VARIANT Value;
            VariantInit(&Value);
            Value.vt = VT_R4;
            Value.fltVal = Quality;
            Options->Write(1, &Prop, &Value);

            if (FAILED(Frame->Initialize(Options.Get())))
                return {};
            if (FAILED(Frame->SetSize(Width, Height)))
                return {};
            WICPixelFormatGUID PixelFormat = GUID_WICPixelFormat24bppBGR;
            if (FAILED(Frame->SetPixelFormat(&PixelFormat)))
                return {};
            const std::size_t PixelCount = static_cast<std::size_t>(Width) * Height;
            if (Bgra.size() < PixelCount * 4)
                return {};
            std::vector<std::uint8_t> Bgr(PixelCount * 3);
            for (std::size_t I = 0; I < PixelCount; ++I)
            {
                Bgr[I * 3 + 0] = Bgra[I * 4 + 0];
                Bgr[I * 3 + 1] = Bgra[I * 4 + 1];
                Bgr[I * 3 + 2] = Bgra[I * 4 + 2];
            }
            const UINT Stride = Width * 3;
            if (FAILED(Frame->WritePixels(Height, Stride, static_cast<UINT>(Bgr.size()),
                    Bgr.data())))
            {
                return {};
            }
            if (FAILED(Frame->Commit()) || FAILED(Encoder->Commit()))
                return {};

            STATSTG Stat{};
            if (FAILED(Stream->Stat(&Stat, STATFLAG_NONAME)) || Stat.cbSize.QuadPart == 0)
                return {};
            const auto Size = static_cast<std::size_t>(Stat.cbSize.QuadPart);
            Bytes Out(Size);
            LARGE_INTEGER Zero{};
            Stream->Seek(Zero, STREAM_SEEK_SET, nullptr);
            ULONG Read = 0;
            if (FAILED(Stream->Read(Out.data(), static_cast<ULONG>(Size), &Read)))
                return {};
            Out.resize(Read);
            return Out;
        }

        auto EncodeWicSourceToJpeg(IWICImagingFactory* Factory, IWICBitmapSource* Source,
            UINT Width, UINT Height, float Quality) -> Bytes
        {
            ComPtr<IStream> Stream;
            if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &Stream)))
                return {};
            ComPtr<IWICBitmapEncoder> Encoder;
            if (FAILED(Factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &Encoder)))
                return {};
            if (FAILED(Encoder->Initialize(Stream.Get(), WICBitmapEncoderNoCache)))
                return {};
            ComPtr<IWICBitmapFrameEncode> Frame;
            ComPtr<IPropertyBag2> Options;
            if (FAILED(Encoder->CreateNewFrame(&Frame, &Options)))
                return {};

            PROPBAG2 Prop{};
            Prop.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
            VARIANT Value;
            VariantInit(&Value);
            Value.vt = VT_R4;
            Value.fltVal = Quality;
            Options->Write(1, &Prop, &Value);

            if (FAILED(Frame->Initialize(Options.Get())))
                return {};
            if (FAILED(Frame->SetSize(Width, Height)))
                return {};
            WICPixelFormatGUID PixelFormat = GUID_WICPixelFormat24bppBGR;
            if (FAILED(Frame->SetPixelFormat(&PixelFormat)))
                return {};
            if (FAILED(Frame->WriteSource(Source, nullptr)))
                return {};
            if (FAILED(Frame->Commit()) || FAILED(Encoder->Commit()))
                return {};

            STATSTG Stat{};
            if (FAILED(Stream->Stat(&Stat, STATFLAG_NONAME)) || Stat.cbSize.QuadPart == 0)
                return {};
            const auto Size = static_cast<std::size_t>(Stat.cbSize.QuadPart);
            Bytes Out(Size);
            LARGE_INTEGER Zero{};
            Stream->Seek(Zero, STREAM_SEEK_SET, nullptr);
            ULONG Read = 0;
            if (FAILED(Stream->Read(Out.data(), static_cast<ULONG>(Size), &Read)))
                return {};
            Out.resize(Read);
            return Out;
        }

        auto FindDesktopWallpaperPath() -> std::wstring
        {
            wchar_t Buffer[MAX_PATH * 2]{};
            if (SystemParametersInfoW(SPI_GETDESKWALLPAPER, static_cast<UINT>(std::size(Buffer)), Buffer, 0) &&
                Buffer[0] != L'\0')
            {
                std::error_code Ec;
                const std::filesystem::path Candidate(Buffer);
                if (std::filesystem::is_regular_file(Candidate, Ec) &&
                    std::filesystem::file_size(Candidate, Ec) > 0)
                {
                    return Candidate.wstring();
                }
            }

            PWSTR RoamingRaw = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &RoamingRaw)) && RoamingRaw)
            {
                const std::filesystem::path Transcoded =
                    std::filesystem::path(RoamingRaw) / L"Microsoft" / L"Windows" / L"Themes" / L"TranscodedWallpaper";
                CoTaskMemFree(RoamingRaw);
                std::error_code Ec;
                if (std::filesystem::is_regular_file(Transcoded, Ec) &&
                    std::filesystem::file_size(Transcoded, Ec) > 0)
                {
                    return Transcoded.wstring();
                }
            }

            wchar_t WinDir[MAX_PATH]{};
            if (GetWindowsDirectoryW(WinDir, static_cast<UINT>(std::size(WinDir))) > 0)
            {
                const std::filesystem::path DefaultImg =
                    std::filesystem::path(WinDir) / L"Web" / L"Wallpaper" / L"Windows" / L"img0.jpg";
                std::error_code Ec;
                if (std::filesystem::is_regular_file(DefaultImg, Ec) &&
                    std::filesystem::file_size(DefaultImg, Ec) > 0)
                {
                    return DefaultImg.wstring();
                }
            }
            return {};
        }

        auto FileLastWriteTick(const std::wstring& Path) -> std::uint64_t
        {
            WIN32_FILE_ATTRIBUTE_DATA Attr{};
            if (!GetFileAttributesExW(Path.c_str(), GetFileExInfoStandard, &Attr))
                return 0;
            return (static_cast<std::uint64_t>(Attr.ftLastWriteTime.dwHighDateTime) << 32) |
                static_cast<std::uint64_t>(Attr.ftLastWriteTime.dwLowDateTime);
        }

        auto LoadScaledWallpaperJpeg(const std::wstring& Path, std::uint16_t MaxW, std::uint16_t MaxH,
            std::size_t MaxBytes, std::uint16_t& OutW, std::uint16_t& OutH) -> Bytes
        {
            const HRESULT CoStatus = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            const bool ShouldUninit = (CoStatus == S_OK || CoStatus == S_FALSE);
            struct CoGuard
            {
                bool Active;
                ~CoGuard()
                {
                    if (Active)
                        CoUninitialize();
                }
            } Guard{ShouldUninit};

            ComPtr<IWICImagingFactory> Factory;
            if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                    IID_PPV_ARGS(&Factory))))
            {
                return {};
            }
            ComPtr<IWICBitmapDecoder> Decoder;
            if (FAILED(Factory->CreateDecoderFromFilename(Path.c_str(), nullptr, GENERIC_READ,
                    WICDecodeMetadataCacheOnDemand, &Decoder)))
            {
                return {};
            }
            ComPtr<IWICBitmapFrameDecode> SourceFrame;
            if (FAILED(Decoder->GetFrame(0, &SourceFrame)))
                return {};
            UINT SrcW = 0;
            UINT SrcH = 0;
            if (FAILED(SourceFrame->GetSize(&SrcW, &SrcH)) || SrcW == 0 || SrcH == 0)
                return {};

            const double ScaleW = static_cast<double>(MaxW) / static_cast<double>(SrcW);
            const double ScaleH = static_cast<double>(MaxH) / static_cast<double>(SrcH);
            const double Scale = std::min({1.0, ScaleW, ScaleH});
            OutW = static_cast<std::uint16_t>(std::max(16, static_cast<int>(SrcW * Scale)));
            OutH = static_cast<std::uint16_t>(std::max(16, static_cast<int>(SrcH * Scale)));

            ComPtr<IWICBitmapScaler> Scaler;
            if (FAILED(Factory->CreateBitmapScaler(&Scaler)) ||
                FAILED(Scaler->Initialize(SourceFrame.Get(), OutW, OutH, WICBitmapInterpolationModeFant)))
            {
                return {};
            }
            ComPtr<IWICFormatConverter> Converter;
            if (FAILED(Factory->CreateFormatConverter(&Converter)) ||
                FAILED(Converter->Initialize(Scaler.Get(), GUID_WICPixelFormat24bppBGR,
                    WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeMedianCut)))
            {
                return {};
            }

            for (const float Quality : {0.78f, 0.58f, 0.38f})
            {
                Bytes Jpeg = EncodeWicSourceToJpeg(Factory.Get(), Converter.Get(), OutW, OutH, Quality);
                if (!Jpeg.empty() && Jpeg.size() <= MaxBytes)
                    return Jpeg;
            }
            return {};
        }

        auto CaptureScaledBgra(std::uint16_t MaxW, std::uint16_t MaxH, std::uint16_t& OutW, std::uint16_t& OutH)
            -> std::vector<std::uint8_t>
        {
            const int SrcX = 0;
            const int SrcY = 0;
            const int SrcW = GetSystemMetrics(SM_CXSCREEN);
            const int SrcH = GetSystemMetrics(SM_CYSCREEN);
            if (SrcW <= 0 || SrcH <= 0)
                return {};

            const double ScaleW = static_cast<double>(MaxW) / static_cast<double>(SrcW);
            const double ScaleH = static_cast<double>(MaxH) / static_cast<double>(SrcH);
            const double Scale = std::min({1.0, ScaleW, ScaleH});
            OutW = static_cast<std::uint16_t>(std::max(16, static_cast<int>(SrcW * Scale)));
            OutH = static_cast<std::uint16_t>(std::max(16, static_cast<int>(SrcH * Scale)));

            HDC ScreenDc = GetDC(nullptr);
            if (!ScreenDc)
                return {};
            HDC MemDc = CreateCompatibleDC(ScreenDc);
            BITMAPINFO Info{};
            Info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            Info.bmiHeader.biWidth = OutW;
            Info.bmiHeader.biHeight = -static_cast<LONG>(OutH);
            Info.bmiHeader.biPlanes = 1;
            Info.bmiHeader.biBitCount = 32;
            Info.bmiHeader.biCompression = BI_RGB;

            void* Bits = nullptr;
            HBITMAP Dib = CreateDIBSection(ScreenDc, &Info, DIB_RGB_COLORS, &Bits, nullptr, 0);
            std::vector<std::uint8_t> Pixels;
            if (MemDc && Dib && Bits)
            {
                const HGDIOBJ Old = SelectObject(MemDc, Dib);
                SetStretchBltMode(MemDc, HALFTONE);
                SetBrushOrgEx(MemDc, 0, 0, nullptr);
                if (StretchBlt(MemDc, 0, 0, OutW, OutH, ScreenDc, SrcX, SrcY, SrcW, SrcH, SRCCOPY))
                {
                    const std::size_t Total = static_cast<std::size_t>(OutW) * OutH * 4;
                    Pixels.resize(Total);
                    std::memcpy(Pixels.data(), Bits, Total);
                }
                SelectObject(MemDc, Old);
            }
            if (Dib)
                DeleteObject(Dib);
            if (MemDc)
                DeleteDC(MemDc);
            ReleaseDC(nullptr, ScreenDc);
            return Pixels;
        }
    }

    auto PreviewSampler::Capture(bool PrivacyActive, bool DesktopReady) -> std::optional<PreviewFrame>
    {
        if (PrivacyActive || !DesktopReady)
        {
            Cached_.reset();
            return std::nullopt;
        }
        const auto Now = std::chrono::steady_clock::now();
        if (Cached_ && LastSample_ != std::chrono::steady_clock::time_point{} && (Now - LastSample_) < MinInterval)
        {
            return Cached_;
        }

        std::uint16_t Width = 0;
        std::uint16_t Height = 0;
        const auto Bgra = CaptureScaledBgra(MaxWidth, MaxHeight, Width, Height);
        if (Bgra.empty())
            return Cached_;

        Bytes Jpeg = EncodeBgraToJpeg(Bgra, Width, Height, 0.55f);
        if (Jpeg.size() > MaxPayloadBytes)
            Jpeg = EncodeBgraToJpeg(Bgra, Width, Height, 0.32f);
        if (Jpeg.empty() || Jpeg.size() > MaxPayloadBytes)
            return Cached_;

        PreviewFrame Result;
        Result.CapturedAtEpochMs = EpochNowMs();
        Result.Width = Width;
        Result.Height = Height;
        Result.JpegBytes = std::move(Jpeg);
        Cached_ = Result;
        LastSample_ = Now;
        return Cached_;
    }

    auto PreviewSampler::CaptureWallpaper() -> std::optional<PreviewFrame>
    {
        const auto Path = FindDesktopWallpaperPath();
        if (Path.empty())
            return std::nullopt;
        const auto Mtime = FileLastWriteTick(Path);
        if (CachedWallpaper_ && CachedWallpaperKey_ == Path && CachedWallpaperMtime_ == Mtime)
            return CachedWallpaper_;

        std::uint16_t Width = 0;
        std::uint16_t Height = 0;
        Bytes Jpeg = LoadScaledWallpaperJpeg(Path, MaxWidth, MaxHeight, MaxPayloadBytes, Width, Height);
        if (Jpeg.empty())
            return std::nullopt;

        PreviewFrame Result;
        Result.CapturedAtEpochMs = EpochNowMs();
        Result.Width = Width;
        Result.Height = Height;
        Result.JpegBytes = std::move(Jpeg);
        CachedWallpaper_ = Result;
        CachedWallpaperKey_ = Path;
        CachedWallpaperMtime_ = Mtime;
        return CachedWallpaper_;
    }

    auto PreviewSampler::Clear() -> void
    {
        Cached_.reset();
        LastSample_ = {};
        CachedWallpaper_.reset();
        CachedWallpaperKey_.clear();
        CachedWallpaperMtime_ = 0;
    }

    auto EncodePreviewFrame(const PreviewFrame& Frame) -> Bytes
    {
        Bytes Out;
        Out.reserve(12 + Frame.JpegBytes.size());
        for (int Shift = 56; Shift >= 0; Shift -= 8)
            Out.push_back(static_cast<std::uint8_t>((Frame.CapturedAtEpochMs >> Shift) & 0xffu));
        Out.push_back(static_cast<std::uint8_t>((Frame.Width >> 8) & 0xffu));
        Out.push_back(static_cast<std::uint8_t>(Frame.Width & 0xffu));
        Out.push_back(static_cast<std::uint8_t>((Frame.Height >> 8) & 0xffu));
        Out.push_back(static_cast<std::uint8_t>(Frame.Height & 0xffu));
        Out.insert(Out.end(), Frame.JpegBytes.begin(), Frame.JpegBytes.end());
        return Out;
    }

    auto DecodePreviewFrame(std::span<const std::uint8_t> Body) -> std::optional<PreviewFrame>
    {
        if (Body.size() <= 12)
            return std::nullopt;
        PreviewFrame Out;
        std::uint64_t Ts = 0;
        for (std::size_t I = 0; I < 8; ++I)
            Ts = (Ts << 8) | Body[I];
        Out.CapturedAtEpochMs = Ts;
        Out.Width = static_cast<std::uint16_t>((static_cast<std::uint16_t>(Body[8]) << 8) | Body[9]);
        Out.Height = static_cast<std::uint16_t>((static_cast<std::uint16_t>(Body[10]) << 8) | Body[11]);
        Out.JpegBytes.assign(Body.begin() + 12, Body.end());
        return Out;
    }
}
