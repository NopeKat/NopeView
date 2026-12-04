#include "decode.h"
#include "log.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <iterator>
#include <new>
#include <string>

/*
 * WIC decoding path. The extension whitelist runs first because it is free and
 * catches the normal case; anything else gets a header sniff. The result is
 * always 32bpp premultiplied BGRA, which Direct2D consumes directly.
 */

using Microsoft::WRL::ComPtr;

namespace nopeview::kernel
{
    namespace
    {

        constexpr std::size_t kSniffBytes = 32;

        /* WIC needs an apartment; callers may be on any thread (#0076). */
        class ScopedCom
        {
        public:
            ScopedCom()
            {
                result_ = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                initialized_ = SUCCEEDED(result_);
            }

            ~ScopedCom()
            {
                if (initialized_)
                {
                    CoUninitialize();
                }
            }

            ScopedCom(const ScopedCom&) = delete;
            ScopedCom& operator=(const ScopedCom&) = delete;

            /* RPC_E_CHANGED_MODE means the thread already has an STA, which is fine. */
            bool Ok() const
            {
                return initialized_ || result_ == RPC_E_CHANGED_MODE;
            }

        private:
            HRESULT result_ = E_FAIL;
            bool initialized_ = false;
        };

        bool EqualsExtension(const wchar_t* extension, const wchar_t* expected)
        {
            return _wcsicmp(extension, expected) == 0;
        }

        /* Returns the text after the last dot of the file name, empty when none. */
        const wchar_t* ExtensionOf(const wchar_t* path)
        {
            const wchar_t* last_dot = nullptr;
            for (const wchar_t* cursor = path; *cursor != L'\0'; ++cursor)
            {
                if (*cursor == L'.')
                {
                    last_dot = cursor + 1;
                }
                else if (*cursor == L'\\' || *cursor == L'/')
                {
                    last_dot = nullptr;
                }
            }

            return last_dot != nullptr ? last_dot : L"";
        }

        nopeview_image_format_t FormatFromContainer(const GUID& container)
        {
            if (container == GUID_ContainerFormatBmp)
            {
                return NOPEVIEW_FORMAT_BMP;
            }
            if (container == GUID_ContainerFormatPng)
            {
                return NOPEVIEW_FORMAT_PNG;
            }
            if (container == GUID_ContainerFormatJpeg)
            {
                return NOPEVIEW_FORMAT_JPEG;
            }
            if (container == GUID_ContainerFormatGif)
            {
                return NOPEVIEW_FORMAT_GIF;
            }
            if (container == GUID_ContainerFormatTiff)
            {
                return NOPEVIEW_FORMAT_TIFF;
            }
            if (container == GUID_ContainerFormatIco)
            {
                return NOPEVIEW_FORMAT_ICO;
            }

            return NOPEVIEW_FORMAT_UNKNOWN;
        }

        /* EXIF orientation, 1 when the frame carries none or the query fails. */
        std::int32_t ReadOrientation(IWICBitmapFrameDecode* frame)
        {
            ComPtr<IWICMetadataQueryReader> reader;
            if (FAILED(frame->GetMetadataQueryReader(&reader)) || reader == nullptr)
            {
                return 1;
            }

            /* JPEG keeps it under APP1, TIFF keeps it in the main IFD. */
            const wchar_t* queries[] = {L"/app1/ifd/{ushort=274}", L"/ifd/{ushort=274}"};
            for (const wchar_t* query : queries)
            {
                PROPVARIANT value;
                PropVariantInit(&value);

                const HRESULT result = reader->GetMetadataByName(query, &value);
                if (SUCCEEDED(result))
                {
                    std::int32_t orientation = 1;
                    if (value.vt == VT_UI2)
                    {
                        orientation = static_cast<std::int32_t>(value.uiVal);
                    }
                    else if (value.vt == VT_UI4)
                    {
                        orientation = static_cast<std::int32_t>(value.ulVal);
                    }

                    PropVariantClear(&value);
                    return orientation >= 1 && orientation <= 8 ? orientation : 1;
                }

                PropVariantClear(&value);
            }

            return 1;
        }

        WICBitmapTransformOptions OrientationToTransform(const std::int32_t orientation)
        {
            switch (orientation)
            {
                case 2:
                    return WICBitmapTransformFlipHorizontal;
                case 3:
                    return WICBitmapTransformRotate180;
                case 4:
                    return WICBitmapTransformFlipVertical;
                case 5:
                    return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate90 |
                                                                  WICBitmapTransformFlipHorizontal);
                case 6:
                    return WICBitmapTransformRotate90;
                case 7:
                    return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate270 |
                                                                  WICBitmapTransformFlipHorizontal);
                case 8:
                    return WICBitmapTransformRotate270;
                default:
                    return WICBitmapTransformRotate0;
            }
        }

        /* ICO files carry several sizes; take the largest one. */
        HRESULT SelectFrame(IWICBitmapDecoder* decoder,
                            const nopeview_image_format_t format,
                            ComPtr<IWICBitmapFrameDecode>* out_frame,
                            std::uint32_t* out_frame_index)
        {
            UINT frame_count = 0;
            const HRESULT count_result = decoder->GetFrameCount(&frame_count);
            if (FAILED(count_result) || frame_count == 0)
            {
                return FAILED(count_result) ? count_result : E_FAIL;
            }

            UINT selected = 0;
            if (format == NOPEVIEW_FORMAT_ICO && frame_count > 1)
            {
                std::uint64_t best_area = 0;
                for (UINT index = 0; index < frame_count; ++index)
                {
                    ComPtr<IWICBitmapFrameDecode> candidate;
                    if (FAILED(decoder->GetFrame(index, candidate.GetAddressOf())))
                    {
                        continue;
                    }

                    UINT width = 0;
                    UINT height = 0;
                    if (FAILED(candidate->GetSize(&width, &height)))
                    {
                        continue;
                    }

                    const std::uint64_t area = static_cast<std::uint64_t>(width) * height;
                    if (area > best_area)
                    {
                        best_area = area;
                        selected = index;
                    }
                }
            }

            const HRESULT frame_result = decoder->GetFrame(selected, out_frame->GetAddressOf());
            if (FAILED(frame_result))
            {
                return frame_result;
            }

            *out_frame_index = selected;
            return S_OK;
        }

        nopeview_result_t MapHResult(const HRESULT result, const wchar_t* stage)
        {
            switch (result)
            {
                case HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND):
                case HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND):
                    RecordError(NOPEVIEW_ERR_NOT_FOUND, stage);
                    return NOPEVIEW_ERR_NOT_FOUND;
                case HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED):
                    RecordError(NOPEVIEW_ERR_IO, stage);
                    return NOPEVIEW_ERR_IO;
                case WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT:
                case WINCODEC_ERR_UNSUPPORTEDOPERATION:
                case WINCODEC_ERR_COMPONENTNOTFOUND:
                    RecordError(NOPEVIEW_ERR_UNSUPPORTED, stage);
                    return NOPEVIEW_ERR_UNSUPPORTED;
                case E_OUTOFMEMORY:
                    RecordError(NOPEVIEW_ERR_OUT_OF_MEMORY, stage);
                    return NOPEVIEW_ERR_OUT_OF_MEMORY;
                default:
                    RecordError(NOPEVIEW_ERR_DECODE, stage);
                    return NOPEVIEW_ERR_DECODE;
            }
        }

        bool IsCancelled(const std::shared_ptr<CancelState>& cancel)
        {
            return cancel != nullptr && cancel->cancelled.load(std::memory_order_acquire);
        }

    } // namespace

    const char* FormatName(const nopeview_image_format_t format)
    {
        switch (format)
        {
            case NOPEVIEW_FORMAT_BMP:
                return "bmp";
            case NOPEVIEW_FORMAT_PNG:
                return "png";
            case NOPEVIEW_FORMAT_JPEG:
                return "jpeg";
            case NOPEVIEW_FORMAT_GIF:
                return "gif";
            case NOPEVIEW_FORMAT_TIFF:
                return "tiff";
            case NOPEVIEW_FORMAT_ICO:
                return "ico";
            default:
                return "unknown";
        }
    }

    nopeview_image_format_t FormatFromExtension(const wchar_t* path)
    {
        if (path == nullptr)
        {
            return NOPEVIEW_FORMAT_UNKNOWN;
        }

        const wchar_t* extension = ExtensionOf(path);

        if (EqualsExtension(extension, L"bmp") || EqualsExtension(extension, L"dib"))
        {
            return NOPEVIEW_FORMAT_BMP;
        }
        if (EqualsExtension(extension, L"png"))
        {
            return NOPEVIEW_FORMAT_PNG;
        }
        if (EqualsExtension(extension, L"jpg") || EqualsExtension(extension, L"jpeg") ||
            EqualsExtension(extension, L"jpe") || EqualsExtension(extension, L"jfif"))
        {
            return NOPEVIEW_FORMAT_JPEG;
        }
        if (EqualsExtension(extension, L"gif"))
        {
            return NOPEVIEW_FORMAT_GIF;
        }
        if (EqualsExtension(extension, L"tif") || EqualsExtension(extension, L"tiff"))
        {
            return NOPEVIEW_FORMAT_TIFF;
        }
        if (EqualsExtension(extension, L"ico"))
        {
            return NOPEVIEW_FORMAT_ICO;
        }

        return NOPEVIEW_FORMAT_UNKNOWN;
    }

    nopeview_image_format_t FormatFromHeader(const std::uint8_t* header, const std::size_t size)
    {
        if (header == nullptr || size < 4)
        {
            return NOPEVIEW_FORMAT_UNKNOWN;
        }

        if (size >= 3 && header[0] == 0xFF && header[1] == 0xD8 && header[2] == 0xFF)
        {
            return NOPEVIEW_FORMAT_JPEG;
        }

        if (size >= 8 && header[0] == 0x89 && header[1] == 0x50 && header[2] == 0x4E && header[3] == 0x47 &&
            header[4] == 0x0D && header[5] == 0x0A && header[6] == 0x1A && header[7] == 0x0A)
        {
            return NOPEVIEW_FORMAT_PNG;
        }

        if (size >= 6 && header[0] == 'G' && header[1] == 'I' && header[2] == 'F' && header[3] == '8' &&
            (header[4] == '7' || header[4] == '9') && header[5] == 'a')
        {
            return NOPEVIEW_FORMAT_GIF;
        }

        if (header[0] == 'B' && header[1] == 'M')
        {
            return NOPEVIEW_FORMAT_BMP;
        }

        if ((header[0] == 'I' && header[1] == 'I' && header[2] == 0x2A && header[3] == 0x00) ||
            (header[0] == 'M' && header[1] == 'M' && header[2] == 0x00 && header[3] == 0x2A))
        {
            return NOPEVIEW_FORMAT_TIFF;
        }

        if (size >= 4 && header[0] == 0x00 && header[1] == 0x00 && header[2] == 0x01 && header[3] == 0x00)
        {
            return NOPEVIEW_FORMAT_ICO;
        }

        return NOPEVIEW_FORMAT_UNKNOWN;
    }

    bool DescribeOrientation(const std::int32_t orientation,
                             bool* mirror_horizontal,
                             bool* mirror_vertical,
                             bool* swap_axes)
    {
        if (mirror_horizontal == nullptr || mirror_vertical == nullptr || swap_axes == nullptr)
        {
            return false;
        }

        *mirror_horizontal = false;
        *mirror_vertical = false;
        *swap_axes = false;

        switch (orientation)
        {
            case 2:
                *mirror_horizontal = true;
                return true;
            case 3:
                *mirror_horizontal = true;
                *mirror_vertical = true;
                return true;
            case 4:
                *mirror_vertical = true;
                return true;
            case 5:
                *mirror_horizontal = true;
                *swap_axes = true;
                return true;
            case 6:
                *swap_axes = true;
                return true;
            case 7:
                *mirror_horizontal = true;
                *swap_axes = true;
                return true;
            case 8:
                *swap_axes = true;
                return true;
            default:
                return true;
        }
    }

    nopeview_result_t DecodeFile(const std::wstring& path,
                                 const std::shared_ptr<CancelState>& cancel,
                                 DecodedImage* out_image)
    {
        if (out_image == nullptr || path.empty())
        {
            RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT, L"decode: output or path is empty");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        *out_image = DecodedImage();

        if (IsCancelled(cancel))
        {
            RecordError(NOPEVIEW_ERR_CANCELLED, L"decode: cancelled before start");
            return NOPEVIEW_ERR_CANCELLED;
        }

        WIN32_FILE_ATTRIBUTE_DATA attributes{};
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attributes) == FALSE)
        {
            const DWORD error = GetLastError();
            const nopeview_result_t code = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
                                               ? NOPEVIEW_ERR_NOT_FOUND
                                               : NOPEVIEW_ERR_IO;
            RecordError(code, L"decode: the file cannot be opened");
            return code;
        }

        if ((attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
        {
            RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT, L"decode: the path is a directory");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        const std::uint64_t file_size =
            (static_cast<std::uint64_t>(attributes.nFileSizeHigh) << 32) | attributes.nFileSizeLow;

        /* Whitelist first: no file access needed for the common case. */
        nopeview_image_format_t hinted = FormatFromExtension(path.c_str());
        if (hinted == NOPEVIEW_FORMAT_UNKNOWN)
        {
            HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
            {
                RecordError(NOPEVIEW_ERR_IO, L"decode: the file cannot be opened for sniffing");
                return NOPEVIEW_ERR_IO;
            }

            std::uint8_t header[kSniffBytes] = {};
            DWORD read = 0;
            const BOOL read_ok = ReadFile(file, header, static_cast<DWORD>(std::size(header)), &read, nullptr);
            CloseHandle(file);

            if (read_ok == FALSE)
            {
                RecordError(NOPEVIEW_ERR_IO, L"decode: the file header cannot be read");
                return NOPEVIEW_ERR_IO;
            }

            hinted = FormatFromHeader(header, read);
            if (hinted == NOPEVIEW_FORMAT_UNKNOWN)
            {
                RecordError(NOPEVIEW_ERR_UNSUPPORTED, L"decode: the file is not a supported image");
                return NOPEVIEW_ERR_UNSUPPORTED;
            }
        }

        ScopedCom com;
        if (!com.Ok())
        {
            RecordError(NOPEVIEW_ERR_INTERNAL, L"decode: COM cannot be initialized");
            return NOPEVIEW_ERR_INTERNAL;
        }

        ComPtr<IWICImagingFactory> factory;
        HRESULT result =
            CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
        if (FAILED(result))
        {
            return MapHResult(result, L"decode: the WIC factory cannot be created");
        }

        ComPtr<IWICBitmapDecoder> decoder;
        result = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                                    &decoder);
        if (FAILED(result))
        {
            return MapHResult(result, L"decode: WIC cannot open the file");
        }

        GUID container{};
        result = decoder->GetContainerFormat(&container);
        const nopeview_image_format_t format =
            SUCCEEDED(result) ? FormatFromContainer(container) : NOPEVIEW_FORMAT_UNKNOWN;

        ComPtr<IWICBitmapFrameDecode> frame;
        std::uint32_t frame_index = 0;
        result = SelectFrame(decoder.Get(), format, &frame, &frame_index);
        if (FAILED(result))
        {
            return MapHResult(result, L"decode: the frame cannot be read");
        }

        const std::int32_t orientation = ReadOrientation(frame.Get());

        /* Apply EXIF orientation before converting, so the pixel copy is upright. */
        ComPtr<IWICBitmapSource> source;
        result = frame.As(&source);
        if (FAILED(result))
        {
            return MapHResult(result, L"decode: the frame cannot be referenced");
        }

        if (orientation != 1)
        {
            ComPtr<IWICBitmapFlipRotator> rotator;
            result = factory->CreateBitmapFlipRotator(&rotator);
            if (FAILED(result))
            {
                return MapHResult(result, L"decode: the rotator cannot be created");
            }

            result = rotator->Initialize(frame.Get(), OrientationToTransform(orientation));
            if (FAILED(result))
            {
                return MapHResult(result, L"decode: the image cannot be rotated");
            }

            result = rotator.As(&source);
            if (FAILED(result))
            {
                return MapHResult(result, L"decode: the rotated image cannot be referenced");
            }
        }

        if (IsCancelled(cancel))
        {
            RecordError(NOPEVIEW_ERR_CANCELLED, L"decode: cancelled after opening the frame");
            return NOPEVIEW_ERR_CANCELLED;
        }

        ComPtr<IWICFormatConverter> converter;
        result = factory->CreateFormatConverter(&converter);
        if (FAILED(result))
        {
            return MapHResult(result, L"decode: the format converter cannot be created");
        }

        result = converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr,
                                       0.0, WICBitmapPaletteTypeCustom);
        if (FAILED(result))
        {
            return MapHResult(result, L"decode: the pixel format is not supported");
        }

        UINT width = 0;
        UINT height = 0;
        result = converter->GetSize(&width, &height);
        if (FAILED(result) || width == 0 || height == 0)
        {
            RecordError(NOPEVIEW_ERR_DECODE, L"decode: the image has no pixels");
            return NOPEVIEW_ERR_DECODE;
        }

        const std::uint64_t stride = static_cast<std::uint64_t>(width) * 4u;
        const std::uint64_t byte_size = stride * height;
        if (byte_size > static_cast<std::uint64_t>(SIZE_MAX) || byte_size > 0xFFFFFFFFull)
        {
            RecordError(NOPEVIEW_ERR_UNSUPPORTED, L"decode: the image is too large for the whole image decoder");
            return NOPEVIEW_ERR_UNSUPPORTED;
        }

        std::vector<std::uint8_t> pixels;
        try
        {
            pixels.resize(static_cast<std::size_t>(byte_size));
        }
        catch (const std::bad_alloc&)
        {
            RecordError(NOPEVIEW_ERR_OUT_OF_MEMORY, L"decode: the pixel buffer cannot be allocated");
            return NOPEVIEW_ERR_OUT_OF_MEMORY;
        }

        if (IsCancelled(cancel))
        {
            RecordError(NOPEVIEW_ERR_CANCELLED, L"decode: cancelled before the pixel copy");
            return NOPEVIEW_ERR_CANCELLED;
        }

        const WICRect rectangle{0, 0, static_cast<INT>(width), static_cast<INT>(height)};
        result =
            converter->CopyPixels(&rectangle, static_cast<UINT>(stride), static_cast<UINT>(byte_size), pixels.data());
        if (FAILED(result))
        {
            pixels.clear();
            pixels.shrink_to_fit();
            return MapHResult(result, L"decode: the pixels cannot be read");
        }

        if (IsCancelled(cancel))
        {
            RecordError(NOPEVIEW_ERR_CANCELLED, L"decode: cancelled after the pixel copy");
            return NOPEVIEW_ERR_CANCELLED;
        }

        out_image->width = width;
        out_image->height = height;
        out_image->stride = static_cast<std::uint32_t>(stride);
        out_image->file_size = file_size;
        out_image->orientation = orientation;
        out_image->format = format != NOPEVIEW_FORMAT_UNKNOWN ? format : hinted;
        out_image->pixels = std::move(pixels);

        log::Fields fields;
        fields.Integer("width", width);
        fields.Integer("height", height);
        fields.String("format", FormatName(out_image->format));
        fields.Integer("bytes", static_cast<std::int64_t>(byte_size));
        fields.Integer("orientation", orientation);
        fields.Integer("frame", frame_index);
        log::Write(log::Level::kDebug, "decode.done", fields);

        return NOPEVIEW_OK;
    }

} // namespace nopeview::kernel
