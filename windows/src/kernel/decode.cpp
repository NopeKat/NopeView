#include "decode.h"
#include "log.h"

#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <shlguid.h>
#include <shlobj.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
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

        bool IsLinkPath(const std::wstring& path)
        {
            const wchar_t* extension = ExtensionOf(path.c_str());
            return _wcsicmp(extension, L"lnk") == 0;
        }

        /* Resolves a .lnk to its file target; false leaves the link unresolved (#0112). */
        bool ResolveLink(const std::wstring& path, std::wstring* out_target)
        {
            ComPtr<IShellLinkW> link;
            HRESULT result =
                CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.GetAddressOf()));
            if (FAILED(result))
            {
                return false;
            }

            ComPtr<IPersistFile> persist;
            result = link.As(&persist);
            if (FAILED(result))
            {
                return false;
            }

            result = persist->Load(path.c_str(), STGM_READ);
            if (FAILED(result))
            {
                return false;
            }

            wchar_t target[MAX_PATH] = {};
            result = link->GetPath(target, static_cast<int>(std::size(target)), nullptr, 0);
            if (FAILED(result) || target[0] == L'\0')
            {
                return false;
            }

            *out_target = target;
            return true;
        }

        /* Follows a file link, so the rest of the decoder only sees real files. */
        bool ResolvePath(const std::wstring& path, std::wstring* out_path)
        {
            if (!IsLinkPath(path))
            {
                *out_path = path;
                return true;
            }

            return ResolveLink(path, out_path);
        }

        /* GIF frame delay in hundredths of a second; zero means unspecified. */
        std::uint32_t ReadFrameDelay(IWICBitmapFrameDecode* frame)
        {
            ComPtr<IWICMetadataQueryReader> reader;
            if (FAILED(frame->GetMetadataQueryReader(&reader)) || reader == nullptr)
            {
                return 0;
            }

            PROPVARIANT value;
            PropVariantInit(&value);
            std::uint32_t delay = 0;

            if (SUCCEEDED(reader->GetMetadataByName(L"/grctlext/Delay", &value)))
            {
                if (value.vt == VT_UI2)
                {
                    delay = value.uiVal;
                }
                else if (value.vt == VT_UI4)
                {
                    delay = value.ulVal;
                }
            }

            PropVariantClear(&value);
            return delay;
        }

        /*
         * Turns one frame into premultiplied BGRA at its final size. The caller
         * decides whether EXIF orientation is applied; GIF frames usually carry
         * none, but the same path keeps the code uniform.
         */
        nopeview_result_t PrepareFrame(IWICImagingFactory* factory,
                                       IWICBitmapDecoder* decoder,
                                       const UINT frame_index,
                                       const bool apply_orientation,
                                       ComPtr<IWICBitmapSource>* out_source,
                                       UINT* out_width,
                                       UINT* out_height,
                                       std::int32_t* out_orientation)
        {
            ComPtr<IWICBitmapFrameDecode> frame;
            HRESULT result = decoder->GetFrame(frame_index, frame.GetAddressOf());
            if (FAILED(result))
            {
                return MapHResult(result, L"decode: the frame cannot be read");
            }

            *out_orientation = apply_orientation ? ReadOrientation(frame.Get()) : 1;

            ComPtr<IWICBitmapSource> source;
            result = frame.As(&source);
            if (FAILED(result))
            {
                return MapHResult(result, L"decode: the frame cannot be referenced");
            }

            if (*out_orientation != 1)
            {
                ComPtr<IWICBitmapFlipRotator> rotator;
                result = factory->CreateBitmapFlipRotator(&rotator);
                if (FAILED(result))
                {
                    return MapHResult(result, L"decode: the rotator cannot be created");
                }

                result = rotator->Initialize(frame.Get(), OrientationToTransform(*out_orientation));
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

            ComPtr<IWICFormatConverter> converter;
            result = factory->CreateFormatConverter(&converter);
            if (FAILED(result))
            {
                return MapHResult(result, L"decode: the format converter cannot be created");
            }

            result = converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                           nullptr, 0.0, WICBitmapPaletteTypeCustom);
            if (FAILED(result))
            {
                return MapHResult(result, L"decode: the pixel format is not supported");
            }

            result = converter->GetSize(out_width, out_height);
            if (FAILED(result) || *out_width == 0 || *out_height == 0)
            {
                RecordError(NOPEVIEW_ERR_DECODE, L"decode: the image has no pixels");
                return NOPEVIEW_ERR_DECODE;
            }

            *out_source = converter;
            return NOPEVIEW_OK;
        }

        /* Copies a prepared frame into a BGRA buffer, checking the size limits. */
        nopeview_result_t CopyFramePixels(IWICBitmapSource* source,
                                          const UINT width,
                                          const UINT height,
                                          const std::shared_ptr<CancelState>& cancel,
                                          std::vector<std::uint8_t>* out_pixels,
                                          std::uint32_t* out_stride)
        {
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
            const HRESULT result =
                source->CopyPixels(&rectangle, static_cast<UINT>(stride), static_cast<UINT>(byte_size), pixels.data());
            if (FAILED(result))
            {
                return MapHResult(result, L"decode: the pixels cannot be read");
            }

            *out_pixels = std::move(pixels);
            *out_stride = static_cast<std::uint32_t>(stride);
            return NOPEVIEW_OK;
        }

        /* A pasted DIB may arrive with an all zero alpha channel; treat it as opaque. */
        void MakeOpaqueWhenAlphaIsEmpty(std::vector<std::uint8_t>& pixels,
                                        const std::uint32_t stride,
                                        const std::uint32_t height)
        {
            bool any_alpha = false;
            for (std::uint32_t y = 0; y < height && !any_alpha; ++y)
            {
                const std::uint8_t* row = pixels.data() + static_cast<std::size_t>(y) * stride;
                for (std::uint32_t x = 0; x < stride; x += 4)
                {
                    if (row[x + 3] != 0)
                    {
                        any_alpha = true;
                        break;
                    }
                }
            }

            if (any_alpha)
            {
                return;
            }

            for (std::uint32_t y = 0; y < height; ++y)
            {
                std::uint8_t* row = pixels.data() + static_cast<std::size_t>(y) * stride;
                for (std::uint32_t x = 0; x < stride; x += 4)
                {
                    row[x + 3] = 255;
                }
            }
        }

        /* Opens a decoder from a path, resolving a shortcut first (#0112/#0110). */
        nopeview_result_t OpenDecoderFromPath(IWICImagingFactory* factory,
                                              const std::wstring& path,
                                              ComPtr<IWICBitmapDecoder>* out_decoder)
        {
            std::wstring resolved;
            if (!ResolvePath(path, &resolved))
            {
                RecordError(NOPEVIEW_ERR_UNSUPPORTED, L"decode: the shortcut target cannot be resolved");
                return NOPEVIEW_ERR_UNSUPPORTED;
            }

            const HRESULT result = factory->CreateDecoderFromFilename(resolved.c_str(), nullptr, GENERIC_READ,
                                                                      WICDecodeMetadataCacheOnDemand,
                                                                      out_decoder->ReleaseAndGetAddressOf());
            if (FAILED(result))
            {
                return MapHResult(result, L"decode: WIC cannot open the file");
            }

            return NOPEVIEW_OK;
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

    bool ResolveFileLink(const std::wstring& path, std::wstring* out_path)
    {
        if (out_path == nullptr)
        {
            return false;
        }

        if (!IsLinkPath(path))
        {
            *out_path = path;
            return true;
        }

        return ResolveLink(path, out_path);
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

        std::wstring resolved;
        if (!ResolvePath(path, &resolved))
        {
            RecordError(NOPEVIEW_ERR_UNSUPPORTED, L"decode: the shortcut target cannot be resolved");
            return NOPEVIEW_ERR_UNSUPPORTED;
        }

        WIN32_FILE_ATTRIBUTE_DATA attributes{};
        if (GetFileAttributesExW(resolved.c_str(), GetFileExInfoStandard, &attributes) == FALSE)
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
        nopeview_image_format_t hinted = FormatFromExtension(resolved.c_str());
        if (hinted == NOPEVIEW_FORMAT_UNKNOWN)
        {
            HANDLE file = CreateFileW(resolved.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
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
        const nopeview_result_t open_result = OpenDecoderFromPath(factory.Get(), resolved, &decoder);
        if (open_result != NOPEVIEW_OK)
        {
            return open_result;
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

        ComPtr<IWICBitmapSource> source;
        UINT width = 0;
        UINT height = 0;
        std::int32_t orientation = 1;
        nopeview_result_t frame_result =
            PrepareFrame(factory.Get(), decoder.Get(), frame_index, true, &source, &width, &height, &orientation);
        if (frame_result != NOPEVIEW_OK)
        {
            return frame_result;
        }

        std::vector<std::uint8_t> pixels;
        std::uint32_t stride = 0;
        frame_result = CopyFramePixels(source.Get(), width, height, cancel, &pixels, &stride);
        if (frame_result != NOPEVIEW_OK)
        {
            return frame_result;
        }

        out_image->width = width;
        out_image->height = height;
        out_image->stride = stride;
        out_image->file_size = file_size;
        out_image->orientation = orientation;
        out_image->format = format != NOPEVIEW_FORMAT_UNKNOWN ? format : hinted;
        out_image->pixels = std::move(pixels);

        log::Fields fields;
        fields.Integer("width", width);
        fields.Integer("height", height);
        fields.String("format", FormatName(out_image->format));
        fields.Integer("bytes", static_cast<std::int64_t>(stride) * height);
        fields.Integer("orientation", orientation);
        fields.Integer("frame", frame_index);
        log::Write(log::Level::kDebug, "decode.done", fields);

        return NOPEVIEW_OK;
    }

    nopeview_result_t DecodeAnimationFile(const std::wstring& path,
                                          const std::shared_ptr<CancelState>& cancel,
                                          DecodedAnimation* out_animation)
    {
        if (out_animation == nullptr || path.empty())
        {
            RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT, L"decode: animation output or path is empty");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        *out_animation = DecodedAnimation();

        if (IsCancelled(cancel))
        {
            RecordError(NOPEVIEW_ERR_CANCELLED, L"decode: cancelled before start");
            return NOPEVIEW_ERR_CANCELLED;
        }

        std::wstring resolved;
        if (!ResolvePath(path, &resolved))
        {
            RecordError(NOPEVIEW_ERR_UNSUPPORTED, L"decode: the shortcut target cannot be resolved");
            return NOPEVIEW_ERR_UNSUPPORTED;
        }

        WIN32_FILE_ATTRIBUTE_DATA attributes{};
        if (GetFileAttributesExW(resolved.c_str(), GetFileExInfoStandard, &attributes) == FALSE)
        {
            RecordError(NOPEVIEW_ERR_NOT_FOUND, L"decode: the file cannot be opened");
            return NOPEVIEW_ERR_NOT_FOUND;
        }

        const std::uint64_t file_size =
            (static_cast<std::uint64_t>(attributes.nFileSizeHigh) << 32) | attributes.nFileSizeLow;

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
        const nopeview_result_t open_result = OpenDecoderFromPath(factory.Get(), resolved, &decoder);
        if (open_result != NOPEVIEW_OK)
        {
            return open_result;
        }

        GUID container{};
        result = decoder->GetContainerFormat(&container);
        const nopeview_image_format_t format =
            SUCCEEDED(result) ? FormatFromContainer(container) : NOPEVIEW_FORMAT_UNKNOWN;

        UINT frame_count = 0;
        result = decoder->GetFrameCount(&frame_count);
        if (FAILED(result) || frame_count == 0)
        {
            RecordError(NOPEVIEW_ERR_DECODE, L"decode: the file has no frames");
            return NOPEVIEW_ERR_DECODE;
        }

        UINT first_frame = 0;
        if (format != NOPEVIEW_FORMAT_GIF)
        {
            ComPtr<IWICBitmapFrameDecode> selected;
            std::uint32_t selected_index = 0;
            result = SelectFrame(decoder.Get(), format, &selected, &selected_index);
            if (FAILED(result))
            {
                return MapHResult(result, L"decode: the frame cannot be read");
            }

            first_frame = selected_index;
            frame_count = 1;
        }

        for (UINT offset = 0; offset < frame_count; ++offset)
        {
            if (IsCancelled(cancel))
            {
                RecordError(NOPEVIEW_ERR_CANCELLED, L"decode: cancelled while reading frames");
                return NOPEVIEW_ERR_CANCELLED;
            }

            const UINT frame_index = format == NOPEVIEW_FORMAT_GIF ? offset : first_frame;

            std::uint32_t delay_hundredths = 0;
            if (format == NOPEVIEW_FORMAT_GIF)
            {
                ComPtr<IWICBitmapFrameDecode> frame;
                if (SUCCEEDED(decoder->GetFrame(frame_index, frame.GetAddressOf())) && frame != nullptr)
                {
                    delay_hundredths = ReadFrameDelay(frame.Get());
                }
            }

            ComPtr<IWICBitmapSource> source;
            UINT width = 0;
            UINT height = 0;
            std::int32_t orientation = 1;
            const nopeview_result_t frame_result =
                PrepareFrame(factory.Get(), decoder.Get(), frame_index, true, &source, &width, &height, &orientation);
            if (frame_result != NOPEVIEW_OK)
            {
                return frame_result;
            }

            DecodedImage image;
            std::uint32_t stride = 0;
            const nopeview_result_t copy_result =
                CopyFramePixels(source.Get(), width, height, cancel, &image.pixels, &stride);
            if (copy_result != NOPEVIEW_OK)
            {
                return copy_result;
            }

            image.width = width;
            image.height = height;
            image.stride = stride;
            image.file_size = file_size;
            image.orientation = orientation;
            image.format = format;

            const std::uint32_t delay_ms = format == NOPEVIEW_FORMAT_GIF && delay_hundredths > 0
                                               ? std::clamp<std::uint32_t>(delay_hundredths * 10u, 10u, 10000u)
                                               : (format == NOPEVIEW_FORMAT_GIF ? 100u : 0u);

            out_animation->frames.push_back(std::move(image));
            out_animation->delays_ms.push_back(delay_ms);
        }

        if (out_animation->frames.empty())
        {
            RecordError(NOPEVIEW_ERR_DECODE, L"decode: no frame could be decoded");
            return NOPEVIEW_ERR_DECODE;
        }

        log::Fields fields;
        fields.Integer("frames", static_cast<std::int64_t>(out_animation->frames.size()));
        fields.String("format", FormatName(format));
        log::Write(log::Level::kDebug, "decode.animation", fields);

        return NOPEVIEW_OK;
    }

    nopeview_result_t DecodeMemory(const void* data, const std::size_t size, DecodedImage* out_image)
    {
        if (data == nullptr || size == 0 || out_image == nullptr)
        {
            RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT, L"decode: memory buffer or output is empty");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        if (size > 0xFFFFFFFFull)
        {
            RecordError(NOPEVIEW_ERR_UNSUPPORTED, L"decode: the memory buffer is too large");
            return NOPEVIEW_ERR_UNSUPPORTED;
        }

        *out_image = DecodedImage();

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

        ComPtr<IWICStream> stream;
        result = factory->CreateStream(stream.GetAddressOf());
        if (FAILED(result))
        {
            return MapHResult(result, L"decode: the memory stream cannot be created");
        }

        result =
            stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<void*>(data)), static_cast<DWORD>(size));
        if (FAILED(result))
        {
            return MapHResult(result, L"decode: the memory stream cannot be initialized");
        }

        ComPtr<IWICBitmapDecoder> decoder;
        result = factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
                                                  decoder.GetAddressOf());
        if (FAILED(result))
        {
            return MapHResult(result, L"decode: the memory image cannot be decoded");
        }

        GUID container{};
        result = decoder->GetContainerFormat(&container);
        const nopeview_image_format_t format =
            SUCCEEDED(result) ? FormatFromContainer(container) : NOPEVIEW_FORMAT_UNKNOWN;

        ComPtr<IWICBitmapSource> source;
        UINT width = 0;
        UINT height = 0;
        std::int32_t orientation = 1;
        nopeview_result_t frame_result =
            PrepareFrame(factory.Get(), decoder.Get(), 0, true, &source, &width, &height, &orientation);
        if (frame_result != NOPEVIEW_OK)
        {
            return frame_result;
        }

        std::vector<std::uint8_t> pixels;
        std::uint32_t stride = 0;
        frame_result = CopyFramePixels(source.Get(), width, height, nullptr, &pixels, &stride);
        if (frame_result != NOPEVIEW_OK)
        {
            return frame_result;
        }

        MakeOpaqueWhenAlphaIsEmpty(pixels, stride, height);

        out_image->width = width;
        out_image->height = height;
        out_image->stride = stride;
        out_image->file_size = size;
        out_image->orientation = orientation;
        out_image->format = format;
        out_image->pixels = std::move(pixels);
        return NOPEVIEW_OK;
    }

    nopeview_result_t CreateThumbnail(const std::wstring& path, const std::uint32_t max_size, DecodedImage* out_image)
    {
        if (out_image == nullptr || path.empty() || max_size == 0)
        {
            RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT, L"decode: thumbnail output, path or size is invalid");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        *out_image = DecodedImage();

        std::wstring resolved;
        if (!ResolvePath(path, &resolved))
        {
            RecordError(NOPEVIEW_ERR_UNSUPPORTED, L"decode: the shortcut target cannot be resolved");
            return NOPEVIEW_ERR_UNSUPPORTED;
        }

        WIN32_FILE_ATTRIBUTE_DATA attributes{};
        if (GetFileAttributesExW(resolved.c_str(), GetFileExInfoStandard, &attributes) == FALSE)
        {
            RecordError(NOPEVIEW_ERR_NOT_FOUND, L"decode: the thumbnail file cannot be opened");
            return NOPEVIEW_ERR_NOT_FOUND;
        }

        const std::uint64_t file_size =
            (static_cast<std::uint64_t>(attributes.nFileSizeHigh) << 32) | attributes.nFileSizeLow;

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
        const nopeview_result_t open_result = OpenDecoderFromPath(factory.Get(), resolved, &decoder);
        if (open_result != NOPEVIEW_OK)
        {
            return open_result;
        }

        GUID container{};
        result = decoder->GetContainerFormat(&container);
        const nopeview_image_format_t format =
            SUCCEEDED(result) ? FormatFromContainer(container) : FormatFromExtension(resolved.c_str());

        ComPtr<IWICBitmapFrameDecode> frame;
        std::uint32_t frame_index = 0;
        result = SelectFrame(decoder.Get(), format, &frame, &frame_index);
        if (FAILED(result))
        {
            return MapHResult(result, L"decode: the thumbnail frame cannot be read");
        }

        const std::int32_t orientation = ReadOrientation(frame.Get());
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
                return MapHResult(result, L"decode: the thumbnail rotator cannot be created");
            }

            result = rotator->Initialize(frame.Get(), OrientationToTransform(orientation));
            if (FAILED(result))
            {
                return MapHResult(result, L"decode: the thumbnail cannot be rotated");
            }

            result = rotator.As(&source);
            if (FAILED(result))
            {
                return MapHResult(result, L"decode: the rotated thumbnail cannot be referenced");
            }
        }

        UINT width = 0;
        UINT height = 0;
        result = source->GetSize(&width, &height);
        if (FAILED(result) || width == 0 || height == 0)
        {
            RecordError(NOPEVIEW_ERR_DECODE, L"decode: the thumbnail has no pixels");
            return NOPEVIEW_ERR_DECODE;
        }

        const double scale =
            std::min({static_cast<double>(max_size) / width, static_cast<double>(max_size) / height, 1.0});
        const UINT thumb_width = std::max<UINT>(1, static_cast<UINT>(std::lround(width * scale)));
        const UINT thumb_height = std::max<UINT>(1, static_cast<UINT>(std::lround(height * scale)));

        ComPtr<IWICBitmapScaler> scaler;
        result = factory->CreateBitmapScaler(scaler.GetAddressOf());
        if (FAILED(result))
        {
            return MapHResult(result, L"decode: the thumbnail scaler cannot be created");
        }

        result = scaler->Initialize(source.Get(), thumb_width, thumb_height, WICBitmapInterpolationModeFant);
        if (FAILED(result))
        {
            return MapHResult(result, L"decode: the thumbnail cannot be scaled");
        }

        ComPtr<IWICFormatConverter> converter;
        result = factory->CreateFormatConverter(converter.GetAddressOf());
        if (FAILED(result))
        {
            return MapHResult(result, L"decode: the thumbnail converter cannot be created");
        }

        result = converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr,
                                       0.0, WICBitmapPaletteTypeCustom);
        if (FAILED(result))
        {
            return MapHResult(result, L"decode: the thumbnail format is not supported");
        }

        std::vector<std::uint8_t> pixels;
        std::uint32_t stride = 0;
        const nopeview_result_t copy_result =
            CopyFramePixels(converter.Get(), thumb_width, thumb_height, nullptr, &pixels, &stride);
        if (copy_result != NOPEVIEW_OK)
        {
            return copy_result;
        }

        out_image->width = thumb_width;
        out_image->height = thumb_height;
        out_image->stride = stride;
        out_image->file_size = file_size;
        out_image->orientation = orientation;
        out_image->format = format != NOPEVIEW_FORMAT_UNKNOWN ? format : NOPEVIEW_FORMAT_UNKNOWN;
        out_image->pixels = std::move(pixels);
        return NOPEVIEW_OK;
    }

    nopeview_result_t EncodePng(const std::wstring& path, const DecodedImage& image)
    {
        if (path.empty() || image.pixels.empty() || image.width == 0 || image.height == 0)
        {
            RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT, L"encode: path or pixels are missing");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        ScopedCom com;
        if (!com.Ok())
        {
            RecordError(NOPEVIEW_ERR_INTERNAL, L"encode: COM cannot be initialized");
            return NOPEVIEW_ERR_INTERNAL;
        }

        ComPtr<IWICImagingFactory> factory;
        HRESULT result =
            CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
        if (FAILED(result))
        {
            return MapHResult(result, L"encode: the WIC factory cannot be created");
        }

        ComPtr<IWICBitmap> bitmap;
        result = factory->CreateBitmapFromMemory(image.width, image.height, GUID_WICPixelFormat32bppPBGRA, image.stride,
                                                 static_cast<UINT>(image.pixels.size()),
                                                 const_cast<BYTE*>(image.pixels.data()), bitmap.GetAddressOf());
        if (FAILED(result))
        {
            return MapHResult(result, L"encode: the bitmap cannot be created");
        }

        ComPtr<IWICFormatConverter> converter;
        result = factory->CreateFormatConverter(converter.GetAddressOf());
        if (FAILED(result))
        {
            return MapHResult(result, L"encode: the converter cannot be created");
        }

        result = converter->Initialize(bitmap.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr,
                                       0.0, WICBitmapPaletteTypeCustom);
        if (FAILED(result))
        {
            return MapHResult(result, L"encode: the pixels cannot be straightened");
        }

        DeleteFileW(path.c_str());

        ComPtr<IWICStream> stream;
        result = factory->CreateStream(stream.GetAddressOf());
        if (FAILED(result))
        {
            return MapHResult(result, L"encode: the output stream cannot be created");
        }

        result = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
        if (FAILED(result))
        {
            return MapHResult(result, L"encode: the output file cannot be opened");
        }

        ComPtr<IWICBitmapEncoder> encoder;
        result = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf());
        if (FAILED(result))
        {
            return MapHResult(result, L"encode: the PNG encoder cannot be created");
        }

        result = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
        if (FAILED(result))
        {
            return MapHResult(result, L"encode: the encoder cannot be initialized");
        }

        ComPtr<IWICBitmapFrameEncode> frame;
        ComPtr<IPropertyBag2> properties;
        result = encoder->CreateNewFrame(frame.GetAddressOf(), properties.GetAddressOf());
        if (FAILED(result))
        {
            return MapHResult(result, L"encode: the frame cannot be created");
        }

        result = frame->Initialize(properties.Get());
        if (FAILED(result))
        {
            return MapHResult(result, L"encode: the frame cannot be initialized");
        }

        result = frame->SetSize(image.width, image.height);
        if (FAILED(result))
        {
            return MapHResult(result, L"encode: the frame size cannot be set");
        }

        WICPixelFormatGUID pixel_format = GUID_WICPixelFormat32bppBGRA;
        result = frame->SetPixelFormat(&pixel_format);
        if (FAILED(result))
        {
            return MapHResult(result, L"encode: the pixel format cannot be set");
        }

        result = frame->WriteSource(converter.Get(), nullptr);
        if (FAILED(result))
        {
            return MapHResult(result, L"encode: the frame cannot be written");
        }

        result = frame->Commit();
        if (FAILED(result))
        {
            return MapHResult(result, L"encode: the frame cannot be committed");
        }

        result = encoder->Commit();
        if (FAILED(result))
        {
            return MapHResult(result, L"encode: the file cannot be committed");
        }

        return NOPEVIEW_OK;
    }

} // namespace nopeview::kernel
