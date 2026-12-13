#include <LanRemote/Platform/Windows/Clipboard.hpp>
#include <LanRemote/Platform/Windows/System.hpp>

#include <windows.h>
#include <aclapi.h>
#include <objbase.h>
#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <memory>

namespace lr::windows
{
    namespace
    {

        using Microsoft::WRL::ComPtr;

        struct ClipboardAccess
        {
            explicit ClipboardAccess(void* Owner) : Open(OpenClipboard(static_cast<HWND>(Owner)) != FALSE)
            {
            }

            ~ClipboardAccess()
            {
                if (Open)
                    CloseClipboard();
            }

            bool Open;
        };

        struct ComScope
        {
            ComScope()
            {
                const HRESULT Result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                Owned = SUCCEEDED(Result);
            }

            ~ComScope()
            {
                if (Owned)
                {
                    CoUninitialize();
                }
            }

            bool Owned = false;
        };

        auto PngClipboardFormat() noexcept
            -> UINT
        {
            static const UINT Format = RegisterClipboardFormatW(L"PNG");
            return Format;
        }

        auto DropEffectClipboardFormat() noexcept
            -> UINT
        {
            static const UINT Format = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
            return Format;
        }

        bool HasImage()
        {
            const auto Png = PngClipboardFormat();
            return (Png != 0 && IsClipboardFormatAvailable(Png)) || IsClipboardFormatAvailable(CF_DIBV5) ||
                IsClipboardFormatAvailable(CF_DIB) || IsClipboardFormatAvailable(CF_BITMAP);
        }

        auto CreateWicFactory()
            -> ComPtr<IWICImagingFactory>
        {
            ComPtr<IWICImagingFactory> Factory;
            if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                    IID_PPV_ARGS(Factory.GetAddressOf()))))
            {
                return {};
            }
            return Factory;
        }

        auto EncodeWicSourceToPng(IWICImagingFactory* Factory, IWICBitmapSource* Source, std::size_t MaxBytes)
            -> Bytes
        {
            if (!Factory || !Source)
            {
                return {};
            }
            ComPtr<IStream> Stream;
            if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, Stream.GetAddressOf())))
            {
                return {};
            }
            ComPtr<IWICBitmapEncoder> Encoder;
            if (FAILED(Factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, Encoder.GetAddressOf())) ||
                FAILED(Encoder->Initialize(Stream.Get(), WICBitmapEncoderNoCache)))
            {
                return {};
            }
            ComPtr<IWICBitmapFrameEncode> Frame;
            if (FAILED(Encoder->CreateNewFrame(Frame.GetAddressOf(), nullptr)) ||
                FAILED(Frame->Initialize(nullptr)))
            {
                return {};
            }
            UINT Width = 0, Height = 0;
            if (FAILED(Source->GetSize(&Width, &Height)) || !Width || !Height || Width > 16384 ||
                Height > 16384)
            {
                return {};
            }
            if (FAILED(Frame->SetSize(Width, Height)))
            {
                return {};
            }
            WICPixelFormatGUID PixelFormat = GUID_WICPixelFormat24bppBGR;
            if (FAILED(Frame->SetPixelFormat(&PixelFormat)) || FAILED(Frame->WriteSource(Source, nullptr)) ||
                FAILED(Frame->Commit()) || FAILED(Encoder->Commit()))
            {
                return {};
            }
            HGLOBAL Memory = nullptr;
            if (FAILED(GetHGlobalFromStream(Stream.Get(), &Memory)) || !Memory)
            {
                return {};
            }
            STATSTG Stat{};
            if (FAILED(Stream->Stat(&Stat, STATFLAG_NONAME)) || Stat.cbSize.QuadPart == 0 ||
                Stat.cbSize.QuadPart > MaxBytes)
            {
                return {};
            }
            const auto Size = static_cast<std::size_t>(Stat.cbSize.QuadPart);
            const auto* Data = static_cast<const std::uint8_t*>(GlobalLock(Memory));
            if (!Data)
            {
                return {};
            }
            Bytes Result(Data, Data + Size);
            GlobalUnlock(Memory);
            return Result;
        }

        auto ValidUtf8NoNul(std::span<const std::uint8_t> Text, std::size_t MaxBytes) noexcept
            -> bool
        {
            if (Text.empty() || Text.size() > MaxBytes)
            {
                return false;
            }
            if (std::ranges::find(Text, 0u) != Text.end())
            {
                return false;
            }
            const int Needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                reinterpret_cast<const char*>(Text.data()), static_cast<int>(Text.size()), nullptr, 0);
            return Needed > 0;
        }

        auto ReadTextWithLimit(void* Window, std::size_t MaxBytes)
            -> ClipboardContent
        {
            const ClipboardAccess Clipboard(Window);
            if (!Clipboard.Open)
                return {ClipboardResult::Unavailable, {}};
            if (IsClipboardFormatAvailable(CF_HDROP) || HasImage())
                return {ClipboardResult::Unavailable, {}};
            auto Handle = GetClipboardData(CF_UNICODETEXT);
            if (!Handle)
                return {ClipboardResult::Empty, {}};
            const auto Size = GlobalSize(Handle) / sizeof(wchar_t);
            const auto* Text = static_cast<const wchar_t*>(GlobalLock(Handle));
            if (!Text || !Size)
            {
                if (Text)
                    GlobalUnlock(Handle);
                return {ClipboardResult::Unavailable, {}};
            }

            struct Unlock
            {
                HGLOBAL Handle;

                ~Unlock()
                {
                    GlobalUnlock(Handle);
                }
            } Unlock{Handle};

            const auto MaxChars = std::min(Size, MaxBytes + 1);
            const auto* End = Text + MaxChars;
            const auto* Terminator = std::find(Text, End, L'\0');
            if (Terminator == End)
                return {Size > MaxBytes ? ClipboardResult::TooLarge : ClipboardResult::Unavailable, {}};
            if (Terminator == Text)
                return {ClipboardResult::Empty, {}};
            auto Output = ToBytes(Utf8({Text, static_cast<std::size_t>(Terminator - Text)}));
            if (Output.size() > MaxBytes)
                return {ClipboardResult::TooLarge, {}};
            if (!ValidUtf8NoNul(Output, MaxBytes))
                return {ClipboardResult::Unavailable, {}};
            return {ClipboardResult::Success, std::move(Output)};
        }

        auto WriteTextWithLimit(void* Window, std::span<const std::uint8_t> Text, std::size_t MaxBytes,
            bool ProtectMedia)
            -> ClipboardResult
        {
            if (!ValidUtf8NoNul(Text, MaxBytes))
                return Text.size() > MaxBytes ? ClipboardResult::TooLarge : ClipboardResult::Unavailable;
            const auto Converted = Wide(String(Text));
            if (Converted.empty())
                return ClipboardResult::Unavailable;
            const ClipboardAccess Clipboard(Window);
            if (!Clipboard.Open)
                return ClipboardResult::Unavailable;
            if (ProtectMedia && (IsClipboardFormatAvailable(CF_HDROP) || HasImage()))
                return ClipboardResult::Unavailable;
            const auto ByteCount = (Converted.size() + 1) * sizeof(wchar_t);
            auto Handle = GlobalAlloc(GMEM_MOVEABLE, ByteCount);
            if (!Handle)
                return ClipboardResult::Unavailable;
            auto* Memory = GlobalLock(Handle);
            if (Memory)
            {
                std::memcpy(Memory, Converted.c_str(), ByteCount);
                GlobalUnlock(Handle);
                if (EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, Handle))
                    return ClipboardResult::Success;
            }
            GlobalFree(Handle);
            return ClipboardResult::Unavailable;
        }

    } // namespace

    auto ClipboardSequence() noexcept
        -> std::uint32_t
    {
        return static_cast<std::uint32_t>(GetClipboardSequenceNumber());
    }

    ClipboardKind ClassifyClipboard(void* Window)
    {
        if (IsClipboardFormatAvailable(CF_HDROP))
            return ClipboardKind::File;
        if (HasImage())
            return ClipboardKind::Image;
        if (IsClipboardFormatAvailable(CF_UNICODETEXT))
        {
            const auto Content = ReadTextClipboardFull(Window);
            if (Content.Result == ClipboardResult::Success)
            {
                const auto Text = String(Content.Text);
                if ((Text.starts_with("https://") || Text.starts_with("http://")) &&
                    Text.find_first_of(" \t\r\n") == std::string::npos)
                    return ClipboardKind::Link;
            }
            return ClipboardKind::Text;
        }
        return ClipboardKind::Empty;
    }

    std::optional<std::filesystem::path> ClipboardFile(void* Window)
    {
        const auto Paths = ClipboardFiles(Window, 2);
        std::error_code Error;
        if (Paths.size() != 1 || !std::filesystem::is_regular_file(Paths.front(), Error) || Error)
            return {};
        return Paths.front();
    }

    auto ClipboardFiles(void* Window, std::size_t MaxItems)
        -> std::vector<std::filesystem::path>
    {
        const ClipboardAccess Clipboard(Window);
        if (!Clipboard.Open)
        {
            return {};
        }
        const auto Files = static_cast<HDROP>(GetClipboardData(CF_HDROP));
        if (!Files)
        {
            return {};
        }
        const auto Count = DragQueryFileW(Files, 0xffffffffu, nullptr, 0);
        if (!Count || Count > MaxItems)
        {
            return {};
        }
        std::vector<std::filesystem::path> Result;
        Result.reserve(Count);
        for (UINT Index = 0; Index < Count; ++Index)
        {
            const auto Length = DragQueryFileW(Files, Index, nullptr, 0);
            if (!Length || Length > 32766)
            {
                continue;
            }
            std::wstring Name(Length + 1, L'\0');
            if (DragQueryFileW(Files, Index, Name.data(), static_cast<UINT>(Name.size())) != Length)
            {
                continue;
            }
            Name.resize(Length);
            std::filesystem::path Path(std::move(Name));
            std::error_code Error;
            if (!Path.is_absolute() || !std::filesystem::exists(Path, Error) || Error)
            {
                continue;
            }
            if (std::filesystem::is_regular_file(Path, Error) || std::filesystem::is_directory(Path, Error))
            {
                Result.push_back(std::move(Path));
            }
        }
        return Result;
    }

    auto WriteFilesClipboard(void* Window, const std::vector<std::filesystem::path>& Paths)
        -> ClipboardResult
    {
        if (Paths.empty() || Paths.size() > MaxRichClipboardFiles)
        {
            return ClipboardResult::Unavailable;
        }
        std::wstring Joined;
        for (const auto& Path : Paths)
        {
            if (Path.empty() || !Path.is_absolute())
            {
                return ClipboardResult::Unavailable;
            }
            const auto Native = Path.native();
            Joined.append(Native);
            Joined.push_back(L'\0');
        }
        Joined.push_back(L'\0');
        const auto TotalBytes = sizeof(DROPFILES) + Joined.size() * sizeof(wchar_t);
        HGLOBAL DropHandle = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, TotalBytes);
        if (!DropHandle)
        {
            return ClipboardResult::Unavailable;
        }
        auto* Drop = static_cast<DROPFILES*>(GlobalLock(DropHandle));
        if (!Drop)
        {
            GlobalFree(DropHandle);
            return ClipboardResult::Unavailable;
        }
        Drop->pFiles = sizeof(DROPFILES);
        Drop->fWide = TRUE;
        std::memcpy(reinterpret_cast<std::uint8_t*>(Drop) + sizeof(DROPFILES), Joined.data(),
            Joined.size() * sizeof(wchar_t));
        GlobalUnlock(DropHandle);

        HGLOBAL EffectHandle = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
        if (EffectHandle)
        {
            if (auto* Effect = static_cast<DWORD*>(GlobalLock(EffectHandle)))
            {
                *Effect = DROPEFFECT_COPY;
                GlobalUnlock(EffectHandle);
            }
            else
            {
                GlobalFree(EffectHandle);
                EffectHandle = nullptr;
            }
        }

        const ClipboardAccess Clipboard(Window);
        if (!Clipboard.Open || !EmptyClipboard() || !SetClipboardData(CF_HDROP, DropHandle))
        {
            GlobalFree(DropHandle);
            if (EffectHandle)
            {
                GlobalFree(EffectHandle);
            }
            return ClipboardResult::Unavailable;
        }
        if (EffectHandle)
        {
            const auto Format = DropEffectClipboardFormat();
            if (!Format || !SetClipboardData(Format, EffectHandle))
            {
                GlobalFree(EffectHandle);
            }
        }
        return ClipboardResult::Success;
    }

    Bytes ClipboardBitmap(void* Window)
    {
        const ClipboardAccess Clipboard(Window);
        if (!Clipboard.Open || !HasImage())
            return {};
        const auto Bitmap = static_cast<HBITMAP>(GetClipboardData(CF_BITMAP));
        BITMAP Shape{};
        if (!Bitmap || GetObjectW(Bitmap, sizeof(Shape), &Shape) != sizeof(Shape) || Shape.bmWidth <= 0 ||
            Shape.bmHeight <= 0)
            return {};
        constexpr auto Offset = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
        const auto Size = std::uint64_t{static_cast<unsigned>(Shape.bmWidth)} * Shape.bmHeight * 4;
        if (Size > 16 * 1024 * 1024)
            return {};
        BITMAPINFO Info{};
        auto& Header = Info.bmiHeader;
        Header.biSize = sizeof(Header);
        Header.biWidth = Shape.bmWidth;
        Header.biHeight = Shape.bmHeight;
        Header.biPlanes = 1;
        Header.biBitCount = 32;
        Header.biCompression = BI_RGB;
        Header.biSizeImage = static_cast<DWORD>(Size);
        Bytes Result(Offset + static_cast<std::size_t>(Size));
        const auto Dc = GetDC(nullptr);
        if (!Dc)
            return {};
        const auto Copied = GetDIBits(Dc, Bitmap, 0, static_cast<UINT>(Shape.bmHeight),
            Result.data() + Offset, &Info, DIB_RGB_COLORS);
        ReleaseDC(nullptr, Dc);
        if (Copied != Shape.bmHeight)
            return {};
        const BITMAPFILEHEADER File{0x4d42, static_cast<DWORD>(Result.size()), 0, 0, Offset};
        std::memcpy(Result.data(), &File, sizeof(File));
        std::memcpy(Result.data() + sizeof(File), &Header, sizeof(Header));
        return Result;
    }

    auto ReadImageClipboardPng(void* Window, std::size_t MaxBytes)
        -> Bytes
    {
        const ClipboardAccess Clipboard(Window);
        if (!Clipboard.Open || !HasImage())
        {
            return {};
        }
        // 优先直接读取原生 PNG 剪贴板格式，零重编码且保留透明通道。
        const auto PngFormat = PngClipboardFormat();
        if (PngFormat && IsClipboardFormatAvailable(PngFormat))
        {
            if (const auto Handle = GetClipboardData(PngFormat))
            {
                const auto Size = GlobalSize(Handle);
                if (Size > 8 && Size <= MaxBytes)
                {
                    if (const auto* Data = static_cast<const std::uint8_t*>(GlobalLock(Handle)))
                    {
                        Bytes Result(Data, Data + Size);
                        GlobalUnlock(Handle);
                        return Result;
                    }
                }
            }
        }
        const auto Bitmap = static_cast<HBITMAP>(GetClipboardData(CF_BITMAP));
        if (!Bitmap)
        {
            return {};
        }
        ComScope Com;
        const auto Factory = CreateWicFactory();
        if (!Factory)
        {
            return {};
        }
        ComPtr<IWICBitmap> Source;
        if (FAILED(Factory->CreateBitmapFromHBITMAP(Bitmap, nullptr, WICBitmapIgnoreAlpha,
                Source.GetAddressOf())))
        {
            return {};
        }
        return EncodeWicSourceToPng(Factory.Get(), Source.Get(), MaxBytes);
    }

    auto WriteImageClipboardPng(void* Window, std::span<const std::uint8_t> PngBytes)
        -> ClipboardResult
    {
        if (PngBytes.empty() || PngBytes.size() > MaxRichClipboardImageBytes)
        {
            return PngBytes.size() > MaxRichClipboardImageBytes ? ClipboardResult::TooLarge
                                                                : ClipboardResult::Unavailable;
        }
        ComScope Com;
        const auto Factory = CreateWicFactory();
        if (!Factory)
        {
            return ClipboardResult::Unavailable;
        }
        ComPtr<IWICStream> Stream;
        if (FAILED(Factory->CreateStream(Stream.GetAddressOf())) ||
            FAILED(Stream->InitializeFromMemory(const_cast<BYTE*>(PngBytes.data()),
                static_cast<DWORD>(PngBytes.size()))))
        {
            return ClipboardResult::Unavailable;
        }
        ComPtr<IWICBitmapDecoder> Decoder;
        if (FAILED(Factory->CreateDecoderFromStream(Stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
                Decoder.GetAddressOf())))
        {
            return ClipboardResult::Unavailable;
        }
        ComPtr<IWICBitmapFrameDecode> Frame;
        if (FAILED(Decoder->GetFrame(0, Frame.GetAddressOf())))
        {
            return ClipboardResult::Unavailable;
        }
        ComPtr<IWICFormatConverter> Converter;
        if (FAILED(Factory->CreateFormatConverter(Converter.GetAddressOf())) ||
            FAILED(Converter->Initialize(Frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                nullptr, 0.0, WICBitmapPaletteTypeCustom)))
        {
            return ClipboardResult::Unavailable;
        }
        UINT Width = 0, Height = 0;
        if (FAILED(Converter->GetSize(&Width, &Height)) || !Width || !Height || Width > 16384 ||
            Height > 16384)
        {
            return ClipboardResult::Unavailable;
        }
        const auto Stride = std::uint64_t{Width} * 4;
        const auto PixelBytes = Stride * Height;
        if (PixelBytes > 64ull * 1024 * 1024)
        {
            return ClipboardResult::TooLarge;
        }
        Bytes TopDown(static_cast<std::size_t>(PixelBytes));
        if (FAILED(Converter->CopyPixels(nullptr, static_cast<UINT>(Stride),
                static_cast<UINT>(TopDown.size()), TopDown.data())))
        {
            return ClipboardResult::Unavailable;
        }

        // 构造自底向上 32-bit BI_RGB DIB，确保所有传统与现代 Windows 应用均能直接 Ctrl+V 粘贴。
        const auto DibSize = sizeof(BITMAPINFOHEADER) + TopDown.size();
        HGLOBAL DibHandle = GlobalAlloc(GMEM_MOVEABLE, DibSize);
        if (!DibHandle)
        {
            return ClipboardResult::Unavailable;
        }
        auto* DibMemory = static_cast<std::uint8_t*>(GlobalLock(DibHandle));
        if (!DibMemory)
        {
            GlobalFree(DibHandle);
            return ClipboardResult::Unavailable;
        }
        BITMAPINFOHEADER Header{};
        Header.biSize = sizeof(Header);
        Header.biWidth = static_cast<LONG>(Width);
        Header.biHeight = static_cast<LONG>(Height);
        Header.biPlanes = 1;
        Header.biBitCount = 32;
        Header.biCompression = BI_RGB;
        Header.biSizeImage = static_cast<DWORD>(TopDown.size());
        std::memcpy(DibMemory, &Header, sizeof(Header));
        auto* DstPixels = DibMemory + sizeof(Header);
        for (UINT Row = 0; Row < Height; ++Row)
        {
            const auto SrcOffset = static_cast<std::size_t>(Height - 1 - Row) * static_cast<std::size_t>(Stride);
            const auto DstOffset = static_cast<std::size_t>(Row) * static_cast<std::size_t>(Stride);
            std::memcpy(DstPixels + DstOffset, TopDown.data() + SrcOffset, static_cast<std::size_t>(Stride));
        }
        GlobalUnlock(DibHandle);

        HGLOBAL PngHandle = GlobalAlloc(GMEM_MOVEABLE, PngBytes.size());
        if (PngHandle)
        {
            if (auto* PngMemory = GlobalLock(PngHandle))
            {
                std::memcpy(PngMemory, PngBytes.data(), PngBytes.size());
                GlobalUnlock(PngHandle);
            }
            else
            {
                GlobalFree(PngHandle);
                PngHandle = nullptr;
            }
        }

        const ClipboardAccess Clipboard(Window);
        if (!Clipboard.Open || !EmptyClipboard() || !SetClipboardData(CF_DIB, DibHandle))
        {
            GlobalFree(DibHandle);
            if (PngHandle)
            {
                GlobalFree(PngHandle);
            }
            return ClipboardResult::Unavailable;
        }
        if (PngHandle)
        {
            const auto Format = PngClipboardFormat();
            if (!Format || !SetClipboardData(Format, PngHandle))
            {
                GlobalFree(PngHandle);
            }
        }
        return ClipboardResult::Success;
    }

    ClipboardContent ReadTextClipboard(void* Window)
    {
        return ReadTextWithLimit(Window, MaxClipboardBytes);
    }

    ClipboardResult WriteTextClipboard(void* Window, std::span<const std::uint8_t> Text, bool ProtectMedia)
    {
        return WriteTextWithLimit(Window, Text, MaxClipboardBytes, ProtectMedia);
    }

    auto ReadTextClipboardFull(void* Window, std::size_t MaxBytes)
        -> ClipboardContent
    {
        return ReadTextWithLimit(Window, MaxBytes);
    }

    auto WriteTextClipboardFull(void* Window, std::span<const std::uint8_t> Text, bool ProtectMedia)
        -> ClipboardResult
    {
        return WriteTextWithLimit(Window, Text, MaxRichClipboardTextBytes, ProtectMedia);
    }

    auto PrepareClipboardStagingDirectory(const std::filesystem::path& Base, bool InteractiveReadable)
        -> std::filesystem::path
    {
        std::error_code Error;
        std::filesystem::create_directories(Base, Error);
        if (Error)
        {
            throw std::runtime_error("clipboard staging root unavailable");
        }
        if (InteractiveReadable)
        {
            PSECURITY_DESCRIPTOR Raw = nullptr;
            // SYSTEM/管理员完全控制，允许本机交互登录用户（IU）读取并粘贴暂存文件。
            if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
                    L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;IU)", SDDL_REVISION_1, &Raw,
                    nullptr))
            {
                const std::unique_ptr<void, decltype(&LocalFree)> Descriptor(Raw, LocalFree);
                PACL Dacl = nullptr;
                BOOL Present = FALSE, Defaulted = FALSE;
                if (GetSecurityDescriptorDacl(Raw, &Present, &Dacl, &Defaulted) && Present && Dacl)
                {
                    SetNamedSecurityInfoW(const_cast<LPWSTR>(Base.c_str()), SE_FILE_OBJECT,
                        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr,
                        Dacl, nullptr);
                }
            }
        }

        // 保留最近 5 个批次目录，自动清理更早的暂存文件防止磁盘膨胀。
        std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> Existing;
        for (const auto& Entry : std::filesystem::directory_iterator(Base, Error))
        {
            if (Entry.is_directory(Error))
            {
                Existing.emplace_back(Entry.last_write_time(Error), Entry.path());
            }
        }
        if (Existing.size() > 5)
        {
            std::ranges::sort(Existing,
                [](const auto& Left, const auto& Right) { return Left.first > Right.first; });
            for (std::size_t Index = 5; Index < Existing.size(); ++Index)
            {
                std::filesystem::remove_all(Existing[Index].second, Error);
            }
        }

        GUID Id{};
        wchar_t Name[40]{};
        if (FAILED(CoCreateGuid(&Id)) || !StringFromGUID2(Id, Name, static_cast<int>(std::size(Name))))
        {
            throw std::runtime_error("could not create clipboard staging batch id");
        }
        std::wstring Folder(Name);
        std::erase_if(Folder, [](wchar_t C) { return C == L'{' || C == L'}'; });
        auto Batch = Base / Folder;
        std::filesystem::create_directories(Batch, Error);
        if (Error)
        {
            throw std::runtime_error("clipboard staging batch unavailable");
        }
        return Batch;
    }

} // namespace lr::windows
