#include <gtest/gtest.h>

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "decode.h"
#include "task.h"

/*
 * P1 decode tests: container recognition, the EXIF orientation table and real
 * WIC decodes of files this test writes to the temp directory.
 */

namespace
{

    std::wstring TempDirectory()
    {
        wchar_t buffer[MAX_PATH] = {};
        const DWORD length = GetTempPathW(MAX_PATH, buffer);
        std::wstring directory(buffer, length);
        directory += L"NopeViewTests";
        CreateDirectoryW(directory.c_str(), nullptr);
        return directory;
    }

    std::wstring TempFile(const wchar_t* name)
    {
        static unsigned counter = 0;
        wchar_t unique[64] = {};
        std::swprintf(unique, std::size(unique), L"%lu-%u-%ls", GetCurrentProcessId(), ++counter, name);
        return TempDirectory() + L"\\" + unique;
    }

    bool WriteAllBytes(const std::wstring& path, const std::vector<std::uint8_t>& bytes)
    {
        HANDLE file =
            CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
        {
            return false;
        }

        DWORD written = 0;
        const BOOL ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
        CloseHandle(file);
        return ok == TRUE && written == bytes.size();
    }

    /* Minimal base64 decoder, enough for the embedded PNG fixture. */
    std::vector<std::uint8_t> DecodeBase64(const std::string& text)
    {
        const std::string alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::vector<std::uint8_t> bytes;
        std::uint32_t buffer = 0;
        int bits = 0;

        for (const char character : text)
        {
            if (character == '=')
            {
                break;
            }

            const std::size_t value = alphabet.find(character);
            if (value == std::string::npos)
            {
                continue;
            }

            buffer = (buffer << 6) | static_cast<std::uint32_t>(value);
            bits += 6;

            if (bits >= 8)
            {
                bits -= 8;
                bytes.push_back(static_cast<std::uint8_t>((buffer >> bits) & 0xFF));
            }
        }

        return bytes;
    }

    void AppendU16(std::vector<std::uint8_t>& out, const std::uint16_t value)
    {
        out.push_back(static_cast<std::uint8_t>(value & 0xFF));
        out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
    }

    void AppendU32(std::vector<std::uint8_t>& out, const std::uint32_t value)
    {
        for (int shift = 0; shift < 32; shift += 8)
        {
            out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFF));
        }
    }

    /* 4x2 24bpp bottom-up BMP; the decoded top row is red, green, blue, white. */
    std::vector<std::uint8_t> BuildBmp24()
    {
        constexpr std::uint32_t width = 4;
        constexpr std::uint32_t height = 2;
        constexpr std::uint32_t stride = 12;

        const std::vector<std::vector<std::uint8_t>> top = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 255}};
        const std::vector<std::vector<std::uint8_t>> bottom = {
            {0, 0, 0}, {128, 128, 128}, {255, 255, 0}, {0, 255, 255}};

        std::vector<std::uint8_t> file;
        file.reserve(54 + stride * height);

        file.push_back('B');
        file.push_back('M');
        AppendU32(file, 54 + stride * height);
        AppendU16(file, 0);
        AppendU16(file, 0);
        AppendU32(file, 54);

        AppendU32(file, 40);
        AppendU32(file, width);
        AppendU32(file, height);
        AppendU16(file, 1);
        AppendU16(file, 24);
        AppendU32(file, 0);
        AppendU32(file, stride * height);
        AppendU32(file, 2835);
        AppendU32(file, 2835);
        AppendU32(file, 0);
        AppendU32(file, 0);

        /* Bottom-up: the last logical row is stored first. */
        for (const auto* row : {&bottom, &top})
        {
            for (const auto& pixel : *row)
            {
                file.push_back(pixel[2]);
                file.push_back(pixel[1]);
                file.push_back(pixel[0]);
            }
        }

        return file;
    }

    /*
     * 2x1 PNG: opaque red then half transparent blue. Produced once with the
     * platform imaging stack, embedded so the test needs no encoder of its own.
     */
    const char kPngBase64[] =
        "iVBORw0KGgoAAAANSUhEUgAAAAIAAAABCAYAAAD0In+KAAAAAXNSR0IArs4c6QAAAARnQU1BAACxjwv8YQUAAAAJcEhZcwAADsMAAA7D"
        "AcdvqGQAAAAOSURBVBhXY/jPwABCDQAPegN+ARr7oQAAAABJRU5ErkJggg==";

    /* 1x1 fully transparent GIF89a. */
    const char kGifBase64[] = "R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7";

    /* 2x1 baseline JPEG: opaque red then opaque blue. */
    const char kJpegBase64[] =
        "/9j/4AAQSkZJRgABAQEAYABgAAD/2wBDAAMCAgMCAgMDAwMEAwMEBQgFBQQEBQoHBwYIDAoMDAsKCwsNDhIQDQ4RDgsLEBYQERMU"
        "FRUVDA8XGBYUGBIUFRT/2wBDAQMEBAUEBQkFBQkUDQsNFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQU"
        "FBQUFBQUFBT/wAARCAABAAIDASIAAhEBAxEB/8QAHwAAAQUBAQEBAQEAAAAAAAAAAAECAwQFBgcICQoL/8QAtRAAAgEDAwIEAwUF"
        "BAQAAAF9AQIDAAQRBRIhMUEGE1FhByJxFDKBkaEII0KxwRVS0fAkM2JyggkKFhcYGRolJicoKSo0NTY3ODk6Q0RFRkdISUpTVFVW"
        "V1hZWmNkZWZnaGlqc3R1dnd4eXqDhIWGh4iJipKTlJWWl5iZmqKjpKWmp6ipqrKztLW2t7i5usLDxMXGx8jJytLT1NXW19jZ2uHi"
        "4+Tl5ufo6erx8vP09fb3+Pn6/8QAHwEAAwEBAQEBAQEBAQAAAAAAAAECAwQFBgcICQoL/8QAtREAAgECBAQDBAcFBAQAAQJ3AAEC"
        "AxEEBSExBhJBUQdhcRMiMoEIFEKRobHBCSMzUvAVYnLRChYkNOEl8RcYGRomJygpKjU2Nzg5OkNERUZHSElKU1RVVldYWVpjZGVm"
        "Z2hpanN0dXZ3eHl6goOEhYaHiImKkpOUlZaXmJmaoqOkpaanqKmqsrO0tba3uLm6wsPExcbHyMnK0tPU1dbX2Nna4uPk5ebn6Onq"
        "8vP09fb3+Pn6/9oADAMBAAIRAxEAPwD4H8Q/8h/Uv+vmX/0M0UUV/ptkP/Ipwn/XuH/pKPAzr/kZ4r/r5P8A9KZ//9k=";

    /* 2x1 little endian TIFF: opaque red then opaque blue. */
    const char kTiffBase64[] =
        "SUkqABQAAACAP8AAB/gGCACAgAAQAP4ABAABAAAAAAAAAAABBAABAAAAAgAAAAEBBAABAAAAAQAAAAIBAwAEAAAA2gAAAAMBAwAB"
        "AAAABQAAAAYBAwABAAAAAgAAABEBBAABAAAACAAAABUBAwABAAAABAAAABYBBAABAAAAAQAAABcBBAABAAAACwAAABoBBQABAAAA"
        "4gAAABsBBQABAAAA6gAAABwBAwABAAAAAQAAACgBAwABAAAAAgAAAD0BAwABAAAAAgAAAFIBAwABAAAAAgAAAAAAAAAIAAgACAAI"
        "AAB3AQDoAwAAAHcBAOgDAAA=";

    /* 1x1 32bpp ICO with an opaque red pixel and an empty AND mask. */
    std::vector<std::uint8_t> BuildIco32()
    {
        std::vector<std::uint8_t> file;

        AppendU16(file, 0);
        AppendU16(file, 1);
        AppendU16(file, 1);

        file.push_back(1);
        file.push_back(1);
        file.push_back(0);
        file.push_back(0);
        AppendU16(file, 1);
        AppendU16(file, 32);
        AppendU32(file, 48);
        AppendU32(file, 22);

        AppendU32(file, 40);
        AppendU32(file, 1);
        AppendU32(file, 2);
        AppendU16(file, 1);
        AppendU16(file, 32);
        AppendU32(file, 0);
        AppendU32(file, 4);
        AppendU32(file, 0);
        AppendU32(file, 0);
        AppendU32(file, 0);
        AppendU32(file, 0);

        file.push_back(0);
        file.push_back(0);
        file.push_back(255);
        file.push_back(255);

        AppendU32(file, 0);
        return file;
    }

    /* Inserts a minimal Exif APP1 segment carrying the 0x0112 orientation tag. */
    std::vector<std::uint8_t> WithExifOrientation(const std::vector<std::uint8_t>& jpeg,
                                                  const std::uint16_t orientation)
    {
        if (jpeg.size() < 2 || jpeg[0] != 0xFF || jpeg[1] != 0xD8)
        {
            return {};
        }

        const std::uint8_t tiff[] = {'I',
                                     'I',
                                     0x2A,
                                     0x00,
                                     0x08,
                                     0x00,
                                     0x00,
                                     0x00,
                                     0x01,
                                     0x00,
                                     0x12,
                                     0x01,
                                     0x03,
                                     0x00,
                                     0x01,
                                     0x00,
                                     0x00,
                                     0x00,
                                     static_cast<std::uint8_t>(orientation & 0xFF),
                                     static_cast<std::uint8_t>((orientation >> 8) & 0xFF),
                                     0x00,
                                     0x00,
                                     0x00,
                                     0x00,
                                     0x00,
                                     0x00};

        std::vector<std::uint8_t> payload = {'E', 'x', 'i', 'f', 0, 0};
        payload.insert(payload.end(), std::begin(tiff), std::end(tiff));

        const std::uint16_t length = static_cast<std::uint16_t>(2 + payload.size());

        /* Keep the JFIF APP0 segment first: the Exif APP1 follows it. */
        std::size_t insert_at = 2;
        if (jpeg.size() >= 6 && jpeg[2] == 0xFF && jpeg[3] == 0xE0)
        {
            const std::size_t app0_length = (static_cast<std::size_t>(jpeg[4]) << 8) | jpeg[5];
            if (4 + app0_length <= jpeg.size())
            {
                insert_at = 4 + app0_length;
            }
        }

        std::vector<std::uint8_t> result;
        result.reserve(jpeg.size() + 4 + payload.size());
        result.insert(result.end(), jpeg.begin(), jpeg.begin() + static_cast<std::ptrdiff_t>(insert_at));
        result.push_back(0xFF);
        result.push_back(0xE1);
        result.push_back(static_cast<std::uint8_t>((length >> 8) & 0xFF));
        result.push_back(static_cast<std::uint8_t>(length & 0xFF));
        result.insert(result.end(), payload.begin(), payload.end());
        result.insert(result.end(), jpeg.begin() + static_cast<std::ptrdiff_t>(insert_at), jpeg.end());
        return result;
    }

    std::shared_ptr<nopeview::kernel::CancelState> MakeCancel()
    {
        return std::make_shared<nopeview::kernel::CancelState>();
    }

} // namespace

TEST(NopeViewDecode, ExtensionWhitelistMapsKnownFormats)
{
    EXPECT_EQ(NOPEVIEW_FORMAT_JPEG, nopeview::kernel::FormatFromExtension(L"C:\\pics\\a.JPG"));
    EXPECT_EQ(NOPEVIEW_FORMAT_JPEG, nopeview::kernel::FormatFromExtension(L"C:\\pics\\a.jpeg"));
    EXPECT_EQ(NOPEVIEW_FORMAT_PNG, nopeview::kernel::FormatFromExtension(L"C:\\pics\\a.png"));
    EXPECT_EQ(NOPEVIEW_FORMAT_GIF, nopeview::kernel::FormatFromExtension(L"C:\\pics\\a.gif"));
    EXPECT_EQ(NOPEVIEW_FORMAT_BMP, nopeview::kernel::FormatFromExtension(L"a.bmp"));
    EXPECT_EQ(NOPEVIEW_FORMAT_TIFF, nopeview::kernel::FormatFromExtension(L"a.tif"));
    EXPECT_EQ(NOPEVIEW_FORMAT_TIFF, nopeview::kernel::FormatFromExtension(L"a.tiff"));
    EXPECT_EQ(NOPEVIEW_FORMAT_ICO, nopeview::kernel::FormatFromExtension(L"a.ico"));
}

TEST(NopeViewDecode, UnknownExtensionIsNotWhitelisted)
{
    EXPECT_EQ(NOPEVIEW_FORMAT_UNKNOWN, nopeview::kernel::FormatFromExtension(L"a.webp"));
    EXPECT_EQ(NOPEVIEW_FORMAT_UNKNOWN, nopeview::kernel::FormatFromExtension(L"a"));
    EXPECT_EQ(NOPEVIEW_FORMAT_UNKNOWN, nopeview::kernel::FormatFromExtension(L"C:\\dir.png\\a.txt"));
    EXPECT_EQ(NOPEVIEW_FORMAT_UNKNOWN, nopeview::kernel::FormatFromExtension(nullptr));
}

TEST(NopeViewDecode, HeaderSniffingRecognisesContainers)
{
    const std::uint8_t jpeg[] = {0xFF, 0xD8, 0xFF, 0xE0};
    const std::uint8_t png[] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    const std::uint8_t gif[] = {'G', 'I', 'F', '8', '9', 'a'};
    const std::uint8_t bmp[] = {'B', 'M', 0x36, 0x00};
    const std::uint8_t tiff_le[] = {'I', 'I', 0x2A, 0x00};
    const std::uint8_t tiff_be[] = {'M', 'M', 0x00, 0x2A};
    const std::uint8_t ico[] = {0x00, 0x00, 0x01, 0x00};
    const std::uint8_t text[] = {'h', 'e', 'l', 'l', 'o'};

    EXPECT_EQ(NOPEVIEW_FORMAT_JPEG, nopeview::kernel::FormatFromHeader(jpeg, std::size(jpeg)));
    EXPECT_EQ(NOPEVIEW_FORMAT_PNG, nopeview::kernel::FormatFromHeader(png, std::size(png)));
    EXPECT_EQ(NOPEVIEW_FORMAT_GIF, nopeview::kernel::FormatFromHeader(gif, std::size(gif)));
    EXPECT_EQ(NOPEVIEW_FORMAT_BMP, nopeview::kernel::FormatFromHeader(bmp, std::size(bmp)));
    EXPECT_EQ(NOPEVIEW_FORMAT_TIFF, nopeview::kernel::FormatFromHeader(tiff_le, std::size(tiff_le)));
    EXPECT_EQ(NOPEVIEW_FORMAT_TIFF, nopeview::kernel::FormatFromHeader(tiff_be, std::size(tiff_be)));
    EXPECT_EQ(NOPEVIEW_FORMAT_ICO, nopeview::kernel::FormatFromHeader(ico, std::size(ico)));
    EXPECT_EQ(NOPEVIEW_FORMAT_UNKNOWN, nopeview::kernel::FormatFromHeader(text, std::size(text)));
}

TEST(NopeViewDecode, OrientationTableDescribesRotation)
{
    bool mirror_horizontal = false;
    bool mirror_vertical = false;
    bool swap_axes = false;

    ASSERT_TRUE(nopeview::kernel::DescribeOrientation(1, &mirror_horizontal, &mirror_vertical, &swap_axes));
    EXPECT_FALSE(mirror_horizontal);
    EXPECT_FALSE(mirror_vertical);
    EXPECT_FALSE(swap_axes);

    ASSERT_TRUE(nopeview::kernel::DescribeOrientation(6, &mirror_horizontal, &mirror_vertical, &swap_axes));
    EXPECT_TRUE(swap_axes);
    EXPECT_FALSE(mirror_vertical);

    ASSERT_TRUE(nopeview::kernel::DescribeOrientation(3, &mirror_horizontal, &mirror_vertical, &swap_axes));
    EXPECT_TRUE(mirror_horizontal);
    EXPECT_TRUE(mirror_vertical);
    EXPECT_FALSE(swap_axes);

    for (std::int32_t orientation = 5; orientation <= 8; ++orientation)
    {
        ASSERT_TRUE(
            nopeview::kernel::DescribeOrientation(orientation, &mirror_horizontal, &mirror_vertical, &swap_axes));
        EXPECT_TRUE(swap_axes) << "orientation " << orientation;
    }
}

TEST(NopeViewDecode, BmpDecodesToPremultipliedBgra)
{
    const std::wstring path = TempFile(L"sample.bmp");
    const std::vector<std::uint8_t> bytes = BuildBmp24();
    ASSERT_TRUE(WriteAllBytes(path, bytes));

    nopeview::kernel::DecodedImage image;
    ASSERT_EQ(NOPEVIEW_OK, nopeview::kernel::DecodeFile(path, MakeCancel(), &image));

    EXPECT_EQ(4u, image.width);
    EXPECT_EQ(2u, image.height);
    EXPECT_EQ(16u, image.stride);
    EXPECT_EQ(NOPEVIEW_FORMAT_BMP, image.format);
    EXPECT_EQ(1, image.orientation);
    EXPECT_EQ(bytes.size(), image.file_size);
    ASSERT_EQ(static_cast<std::size_t>(image.stride) * image.height, image.pixels.size());

    /* Top left is red: BGRA with a fully opaque alpha. */
    EXPECT_EQ(0, image.pixels[0]);
    EXPECT_EQ(0, image.pixels[1]);
    EXPECT_EQ(255, image.pixels[2]);
    EXPECT_EQ(255, image.pixels[3]);

    /* Top row, third pixel is blue. */
    const std::size_t blue = 8;
    EXPECT_EQ(255, image.pixels[blue]);
    EXPECT_EQ(0, image.pixels[blue + 1]);
    EXPECT_EQ(0, image.pixels[blue + 2]);
    EXPECT_EQ(255, image.pixels[blue + 3]);

    DeleteFileW(path.c_str());
}

TEST(NopeViewDecode, PngKeepsAlphaThroughWic)
{
    const std::wstring path = TempFile(L"sample.png");
    ASSERT_TRUE(WriteAllBytes(path, DecodeBase64(kPngBase64)));

    nopeview::kernel::DecodedImage image;
    ASSERT_EQ(NOPEVIEW_OK, nopeview::kernel::DecodeFile(path, MakeCancel(), &image));

    EXPECT_EQ(2u, image.width);
    EXPECT_EQ(1u, image.height);
    EXPECT_EQ(8u, image.stride);
    EXPECT_EQ(NOPEVIEW_FORMAT_PNG, image.format);
    ASSERT_EQ(8u, image.pixels.size());

    /* First pixel is opaque red, second is half transparent blue. */
    EXPECT_EQ(0, image.pixels[0]);
    EXPECT_EQ(0, image.pixels[1]);
    EXPECT_EQ(255, image.pixels[2]);
    EXPECT_EQ(255, image.pixels[3]);

    EXPECT_EQ(128, image.pixels[4]);
    EXPECT_EQ(0, image.pixels[5]);
    EXPECT_EQ(0, image.pixels[6]);
    EXPECT_EQ(128, image.pixels[7]);

    DeleteFileW(path.c_str());
}

TEST(NopeViewDecode, UnsupportedContentIsRejected)
{
    const std::wstring path = TempFile(L"notes.txt");
    const std::string text = "this is not an image";
    ASSERT_TRUE(WriteAllBytes(path, std::vector<std::uint8_t>(text.begin(), text.end())));

    nopeview::kernel::DecodedImage image;
    EXPECT_EQ(NOPEVIEW_ERR_UNSUPPORTED, nopeview::kernel::DecodeFile(path, MakeCancel(), &image));

    DeleteFileW(path.c_str());
}

TEST(NopeViewDecode, MissingFileReportsNotFound)
{
    nopeview::kernel::DecodedImage image;
    EXPECT_EQ(NOPEVIEW_ERR_NOT_FOUND, nopeview::kernel::DecodeFile(L"Z:\\nopeview\\missing.png", MakeCancel(), &image));
}

TEST(NopeViewDecode, CorruptImageFailsWithoutCrashing)
{
    const std::wstring path = TempFile(L"broken.png");
    const std::vector<std::uint8_t> garbage(64, 0x42);
    ASSERT_TRUE(WriteAllBytes(path, garbage));

    nopeview::kernel::DecodedImage image;
    const nopeview_result_t result = nopeview::kernel::DecodeFile(path, MakeCancel(), &image);

    /* WIC either finds no decoder or fails inside it; both are honest failures. */
    EXPECT_EQ(NOPEVIEW_ERR_UNSUPPORTED, result);

    DeleteFileW(path.c_str());
}

TEST(NopeViewDecode, CancelledTokenStopsDecode)
{
    const std::wstring path = TempFile(L"cancelled.bmp");
    ASSERT_TRUE(WriteAllBytes(path, BuildBmp24()));

    const auto cancel = MakeCancel();
    cancel->cancelled.store(true);

    nopeview::kernel::DecodedImage image;
    EXPECT_EQ(NOPEVIEW_ERR_CANCELLED, nopeview::kernel::DecodeFile(path, cancel, &image));

    DeleteFileW(path.c_str());
}

TEST(NopeViewDecode, GifDecodesSingleFrame)
{
    const std::wstring path = TempFile(L"sample.gif");
    ASSERT_TRUE(WriteAllBytes(path, DecodeBase64(kGifBase64)));

    nopeview::kernel::DecodedImage image;
    ASSERT_EQ(NOPEVIEW_OK, nopeview::kernel::DecodeFile(path, MakeCancel(), &image));

    EXPECT_EQ(1u, image.width);
    EXPECT_EQ(1u, image.height);
    EXPECT_EQ(4u, image.stride);
    EXPECT_EQ(NOPEVIEW_FORMAT_GIF, image.format);
    EXPECT_EQ(4u, image.pixels.size());

    DeleteFileW(path.c_str());
}

TEST(NopeViewDecode, JpegDecodesToBgra)
{
    const std::wstring path = TempFile(L"sample.jpg");
    ASSERT_TRUE(WriteAllBytes(path, DecodeBase64(kJpegBase64)));

    nopeview::kernel::DecodedImage image;
    ASSERT_EQ(NOPEVIEW_OK, nopeview::kernel::DecodeFile(path, MakeCancel(), &image));

    EXPECT_EQ(2u, image.width);
    EXPECT_EQ(1u, image.height);
    EXPECT_EQ(8u, image.stride);
    EXPECT_EQ(NOPEVIEW_FORMAT_JPEG, image.format);
    ASSERT_EQ(8u, image.pixels.size());
    EXPECT_EQ(255, image.pixels[3]);
    EXPECT_EQ(255, image.pixels[7]);

    DeleteFileW(path.c_str());
}

TEST(NopeViewDecode, TiffDecodesToBgra)
{
    const std::wstring path = TempFile(L"sample.tif");
    ASSERT_TRUE(WriteAllBytes(path, DecodeBase64(kTiffBase64)));

    nopeview::kernel::DecodedImage image;
    ASSERT_EQ(NOPEVIEW_OK, nopeview::kernel::DecodeFile(path, MakeCancel(), &image));

    EXPECT_EQ(2u, image.width);
    EXPECT_EQ(1u, image.height);
    EXPECT_EQ(8u, image.stride);
    EXPECT_EQ(NOPEVIEW_FORMAT_TIFF, image.format);
    ASSERT_EQ(8u, image.pixels.size());
    EXPECT_EQ(255, image.pixels[3]);
    EXPECT_EQ(255, image.pixels[7]);

    DeleteFileW(path.c_str());
}

TEST(NopeViewDecode, IcoDecodesToBgra)
{
    const std::wstring path = TempFile(L"sample.ico");
    ASSERT_TRUE(WriteAllBytes(path, BuildIco32()));

    nopeview::kernel::DecodedImage image;
    ASSERT_EQ(NOPEVIEW_OK, nopeview::kernel::DecodeFile(path, MakeCancel(), &image));

    EXPECT_EQ(1u, image.width);
    EXPECT_EQ(1u, image.height);
    EXPECT_EQ(4u, image.stride);
    EXPECT_EQ(NOPEVIEW_FORMAT_ICO, image.format);
    ASSERT_EQ(4u, image.pixels.size());
    EXPECT_EQ(0, image.pixels[0]);
    EXPECT_EQ(0, image.pixels[1]);
    EXPECT_EQ(255, image.pixels[2]);
    EXPECT_EQ(255, image.pixels[3]);

    DeleteFileW(path.c_str());
}

TEST(NopeViewDecode, ExifOrientationIsAppliedDuringDecode)
{
    /* The base JPEG is 2x1; a 90 degree rotation has to report 1x2. */
    std::vector<std::uint8_t> bytes = WithExifOrientation(DecodeBase64(kJpegBase64), 6);
    ASSERT_FALSE(bytes.empty());

    const std::wstring path = TempFile(L"rotated.jpg");
    ASSERT_TRUE(WriteAllBytes(path, bytes));

    nopeview::kernel::DecodedImage image;
    ASSERT_EQ(NOPEVIEW_OK, nopeview::kernel::DecodeFile(path, MakeCancel(), &image));

    EXPECT_EQ(6, image.orientation);
    EXPECT_EQ(1u, image.width);
    EXPECT_EQ(2u, image.height);
    EXPECT_EQ(4u, image.stride);
    EXPECT_EQ(bytes.size(), image.file_size);

    DeleteFileW(path.c_str());
}

TEST(NopeViewDecode, FormatNameIsStable)
{
    EXPECT_STREQ("bmp", nopeview::kernel::FormatName(NOPEVIEW_FORMAT_BMP));
    EXPECT_STREQ("png", nopeview::kernel::FormatName(NOPEVIEW_FORMAT_PNG));
    EXPECT_STREQ("jpeg", nopeview::kernel::FormatName(NOPEVIEW_FORMAT_JPEG));
    EXPECT_STREQ("gif", nopeview::kernel::FormatName(NOPEVIEW_FORMAT_GIF));
    EXPECT_STREQ("tiff", nopeview::kernel::FormatName(NOPEVIEW_FORMAT_TIFF));
    EXPECT_STREQ("ico", nopeview::kernel::FormatName(NOPEVIEW_FORMAT_ICO));
    EXPECT_STREQ("unknown", nopeview::kernel::FormatName(NOPEVIEW_FORMAT_UNKNOWN));
}

TEST(NopeViewDecode, HeaderSniffingRejectsShortOrNullInput)
{
    const std::uint8_t three[] = {0xFF, 0xD8, 0xFF};
    EXPECT_EQ(NOPEVIEW_FORMAT_UNKNOWN, nopeview::kernel::FormatFromHeader(three, std::size(three)));
    EXPECT_EQ(NOPEVIEW_FORMAT_UNKNOWN, nopeview::kernel::FormatFromHeader(nullptr, 8));
}

TEST(NopeViewDecode, OrientationDescriptionRejectsNullOutputs)
{
    bool mirror_horizontal = false;
    bool mirror_vertical = false;
    bool swap_axes = false;

    EXPECT_FALSE(nopeview::kernel::DescribeOrientation(6, nullptr, &mirror_vertical, &swap_axes));
    EXPECT_FALSE(nopeview::kernel::DescribeOrientation(6, &mirror_horizontal, nullptr, &swap_axes));
    EXPECT_FALSE(nopeview::kernel::DescribeOrientation(6, &mirror_horizontal, &mirror_vertical, nullptr));
}

TEST(NopeViewDecode, DirectoryPathIsRejected)
{
    const std::wstring path = TempFile(L"directory.bmp");
    ASSERT_NE(FALSE, CreateDirectoryW(path.c_str(), nullptr));

    nopeview::kernel::DecodedImage image;
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview::kernel::DecodeFile(path, MakeCancel(), &image));

    RemoveDirectoryW(path.c_str());
}

TEST(NopeViewDecode, EmptyPathAndNullOutputAreRejected)
{
    nopeview::kernel::DecodedImage image;
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview::kernel::DecodeFile(L"", MakeCancel(), &image));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview::kernel::DecodeFile(L"anything.png", MakeCancel(), nullptr));
}
