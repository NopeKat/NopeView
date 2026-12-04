#include <gtest/gtest.h>

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cwchar>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "nopeview/nopeview.h"

/*
 * P1 document and view tests. Documents are opened through the public C ABI so
 * the handles stay inside the kernel module that allocates them; the view math
 * itself is covered by view_test.cpp.
 */

namespace
{

    std::wstring TempDirectory()
    {
        wchar_t buffer[MAX_PATH] = {};
        const DWORD length = GetTempPathW(MAX_PATH, buffer);
        std::wstring directory(buffer, length);
        directory += L"NopeViewDocumentTests";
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

    bool WaitForEvent(nopeview_event_queue_t queue, nopeview_event_t* event)
    {
        for (int attempt = 0; attempt < 2000; ++attempt)
        {
            std::size_t count = 0;
            if (nopeview_event_queue_poll(queue, event, 1, &count) != NOPEVIEW_OK)
            {
                return false;
            }

            if (count > 0)
            {
                return true;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        return false;
    }

    class DocumentTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            path_ = TempFile(L"document.bmp");
            ASSERT_TRUE(WriteAllBytes(path_, BuildBmp24()));
            ASSERT_EQ(NOPEVIEW_OK, nopeview_runtime_create(&runtime_));
        }

        void TearDown() override
        {
            if (document_ != nullptr)
            {
                EXPECT_EQ(NOPEVIEW_OK, nopeview_document_close(document_));
                document_ = nullptr;
            }

            if (runtime_ != nullptr)
            {
                EXPECT_EQ(NOPEVIEW_OK, nopeview_runtime_destroy(runtime_));
                runtime_ = nullptr;
            }

            DeleteFileW(path_.c_str());
        }

        void OpenDocument()
        {
            ASSERT_EQ(NOPEVIEW_OK, nopeview_document_open(runtime_, path_.c_str(), &document_));
            ASSERT_NE(nullptr, document_);
        }

        nopeview_runtime_t runtime_ = nullptr;
        nopeview_document_t document_ = nullptr;
        std::wstring path_;
    };

} // namespace

TEST_F(DocumentTest, OpenReportsInfoAndBorrowedPixels)
{
    OpenDocument();

    nopeview_document_info_t info{};
    info.struct_size = static_cast<std::uint32_t>(sizeof(info));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_document_get_info(document_, &info));

    EXPECT_EQ(sizeof(nopeview_document_info_t), info.struct_size);
    EXPECT_EQ(NOPEVIEW_DOCUMENT_INFO_STRUCT_VERSION, info.struct_version);
    EXPECT_EQ(4u, info.width);
    EXPECT_EQ(2u, info.height);
    EXPECT_EQ(NOPEVIEW_FORMAT_BMP, info.format);
    EXPECT_EQ(1, info.orientation);
    EXPECT_EQ(BuildBmp24().size(), info.file_size);

    nopeview_image_t image{};
    image.struct_size = static_cast<std::uint32_t>(sizeof(image));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_document_get_image(document_, &image));

    EXPECT_EQ(sizeof(nopeview_image_t), image.struct_size);
    EXPECT_EQ(NOPEVIEW_IMAGE_STRUCT_VERSION, image.struct_version);
    EXPECT_EQ(4u, image.width);
    EXPECT_EQ(2u, image.height);
    EXPECT_EQ(16u, image.stride);
    EXPECT_EQ(NOPEVIEW_PIXEL_FORMAT_BGRA8_PREMULTIPLIED, image.pixel_format);
    EXPECT_EQ(32u, image.byte_size);
    ASSERT_NE(nullptr, image.pixels);

    const auto* pixels = static_cast<const std::uint8_t*>(image.pixels);
    EXPECT_EQ(0, pixels[0]);
    EXPECT_EQ(0, pixels[1]);
    EXPECT_EQ(255, pixels[2]);
    EXPECT_EQ(255, pixels[3]);
}

TEST_F(DocumentTest, OpenRejectsInvalidArguments)
{
    nopeview_document_t document = nullptr;

    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_document_open(nullptr, path_.c_str(), &document));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_document_open(runtime_, nullptr, &document));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_document_open(runtime_, path_.c_str(), nullptr));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_document_open(runtime_, L"", &document));
    EXPECT_EQ(nullptr, document);
}

TEST_F(DocumentTest, InfoAndImageRejectUndersizedStructures)
{
    OpenDocument();

    nopeview_document_info_t info{};
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_document_get_info(document_, nullptr));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_document_get_info(document_, &info));
    info.struct_size = static_cast<std::uint32_t>(sizeof(info)) - 1u;
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_document_get_info(document_, &info));

    nopeview_image_t image{};
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_document_get_image(document_, nullptr));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_document_get_image(document_, &image));
    image.struct_size = static_cast<std::uint32_t>(sizeof(image)) - 1u;
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_document_get_image(document_, &image));
}

TEST_F(DocumentTest, LargerStructuresKeepTheirTail)
{
    OpenDocument();

    struct PaddedInfo
    {
        nopeview_document_info_t info;
        std::uint64_t tail[2];
    };

    PaddedInfo padded{};
    padded.info.struct_size = static_cast<std::uint32_t>(sizeof(PaddedInfo));
    padded.tail[0] = 0xAAAAAAAAull;
    padded.tail[1] = 0xBBBBBBBBull;

    ASSERT_EQ(NOPEVIEW_OK, nopeview_document_get_info(document_, &padded.info));
    EXPECT_EQ(sizeof(nopeview_document_info_t), padded.info.struct_size);
    EXPECT_EQ(NOPEVIEW_DOCUMENT_INFO_STRUCT_VERSION, padded.info.struct_version);
    EXPECT_EQ(0xAAAAAAAAull, padded.tail[0]);
    EXPECT_EQ(0xBBBBBBBBull, padded.tail[1]);

    struct PaddedImage
    {
        nopeview_image_t image;
        std::uint64_t tail[2];
    };

    PaddedImage image{};
    image.image.struct_size = static_cast<std::uint32_t>(sizeof(PaddedImage));
    image.tail[0] = 0xCCCCCCCCull;
    image.tail[1] = 0xDDDDDDDDull;

    ASSERT_EQ(NOPEVIEW_OK, nopeview_document_get_image(document_, &image.image));
    EXPECT_EQ(sizeof(nopeview_image_t), image.image.struct_size);
    EXPECT_EQ(NOPEVIEW_IMAGE_STRUCT_VERSION, image.image.struct_version);
    EXPECT_EQ(0xCCCCCCCCull, image.tail[0]);
    EXPECT_EQ(0xDDDDDDDDull, image.tail[1]);
}

TEST_F(DocumentTest, AsyncOpenPublishesReadyEvent)
{
    nopeview_task_t pool = nullptr;
    nopeview_event_queue_t queue = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_task_pool_create(1, &pool));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_create(&queue));

    ASSERT_EQ(NOPEVIEW_OK,
              nopeview_document_open_async(pool, path_.c_str(), NOPEVIEW_PRIORITY_HIGH, nullptr, queue, 77));

    nopeview_event_t event{};
    ASSERT_TRUE(WaitForEvent(queue, &event));

    EXPECT_EQ(NOPEVIEW_EVENT_DOCUMENT_READY, event.type);
    EXPECT_EQ(77u, event.request_id);
    EXPECT_EQ(NOPEVIEW_OK, event.result);
    EXPECT_EQ(4u, event.width);
    EXPECT_EQ(2u, event.height);
    EXPECT_EQ(NOPEVIEW_FORMAT_BMP, event.format);
    ASSERT_NE(nullptr, event.document);
    EXPECT_EQ(NOPEVIEW_OK, nopeview_document_close(event.document));

    EXPECT_EQ(NOPEVIEW_OK, nopeview_event_queue_destroy(queue));
    EXPECT_EQ(NOPEVIEW_OK, nopeview_task_pool_destroy(pool));
}

TEST_F(DocumentTest, AsyncOpenPublishesFailureEvent)
{
    nopeview_task_t pool = nullptr;
    nopeview_event_queue_t queue = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_task_pool_create(1, &pool));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_create(&queue));

    const std::wstring missing = path_ + L".missing.png";
    ASSERT_EQ(NOPEVIEW_OK,
              nopeview_document_open_async(pool, missing.c_str(), NOPEVIEW_PRIORITY_NORMAL, nullptr, queue, 88));

    nopeview_event_t event{};
    ASSERT_TRUE(WaitForEvent(queue, &event));

    EXPECT_EQ(NOPEVIEW_EVENT_DOCUMENT_FAILED, event.type);
    EXPECT_EQ(88u, event.request_id);
    EXPECT_EQ(NOPEVIEW_ERR_NOT_FOUND, event.result);
    EXPECT_EQ(nullptr, event.document);
    EXPECT_NE(L'\0', event.message[0]);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_event_queue_destroy(queue));
    EXPECT_EQ(NOPEVIEW_OK, nopeview_task_pool_destroy(pool));
}

TEST_F(DocumentTest, AsyncOpenRejectsInvalidArguments)
{
    nopeview_task_t pool = nullptr;
    nopeview_event_queue_t queue = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_task_pool_create(1, &pool));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_create(&queue));

    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT,
              nopeview_document_open_async(nullptr, path_.c_str(), 0, nullptr, queue, 1));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_document_open_async(pool, nullptr, 0, nullptr, queue, 1));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_document_open_async(pool, L"", 0, nullptr, queue, 1));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_document_open_async(pool, path_.c_str(), 0, nullptr, nullptr, 1));

    EXPECT_EQ(NOPEVIEW_OK, nopeview_event_queue_destroy(queue));
    EXPECT_EQ(NOPEVIEW_OK, nopeview_task_pool_destroy(pool));
}

TEST_F(DocumentTest, AsyncOpenWithCancelledTokenPublishesCancelledEvent)
{
    nopeview_task_t pool = nullptr;
    nopeview_event_queue_t queue = nullptr;
    nopeview_cancel_token_t token = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_task_pool_create(1, &pool));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_create(&queue));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_create(1234, &token));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_cancel(token));

    ASSERT_EQ(NOPEVIEW_OK, nopeview_document_open_async(pool, path_.c_str(), NOPEVIEW_PRIORITY_HIGH, token, queue, 99));

    nopeview_event_t event{};
    ASSERT_TRUE(WaitForEvent(queue, &event));

    EXPECT_EQ(NOPEVIEW_EVENT_DOCUMENT_FAILED, event.type);
    EXPECT_EQ(99u, event.request_id);
    EXPECT_EQ(NOPEVIEW_ERR_CANCELLED, event.result);
    EXPECT_EQ(nullptr, event.document);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_cancel_token_destroy(token));
    EXPECT_EQ(NOPEVIEW_OK, nopeview_event_queue_destroy(queue));
    EXPECT_EQ(NOPEVIEW_OK, nopeview_task_pool_destroy(pool));
}

TEST_F(DocumentTest, ViewStartsFitAndCentresWhenViewportIsSet)
{
    OpenDocument();

    nopeview_view_t view = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_create(document_, &view));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_set_viewport(view, 800.0, 600.0));

    nopeview_view_state_t state{};
    state.struct_size = static_cast<std::uint32_t>(sizeof(state));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_get_state(view, &state));

    EXPECT_EQ(sizeof(nopeview_view_state_t), state.struct_size);
    EXPECT_EQ(NOPEVIEW_VIEW_STATE_STRUCT_VERSION, state.struct_version);
    EXPECT_EQ(NOPEVIEW_ZOOM_FIT, state.mode);
    EXPECT_DOUBLE_EQ(1.0, state.zoom);
    EXPECT_DOUBLE_EQ(398.0, state.offset_x);
    EXPECT_DOUBLE_EQ(299.0, state.offset_y);
    EXPECT_DOUBLE_EQ(800.0, state.viewport_width);
    EXPECT_DOUBLE_EQ(600.0, state.viewport_height);
    EXPECT_EQ(4u, state.image_width);
    EXPECT_EQ(2u, state.image_height);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_view_destroy(view));
}

TEST_F(DocumentTest, ViewSetZoomClampsToTheFixedRange)
{
    OpenDocument();

    nopeview_view_t view = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_create(document_, &view));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_set_viewport(view, 800.0, 600.0));

    nopeview_view_state_t state{};
    state.struct_size = static_cast<std::uint32_t>(sizeof(state));

    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_set_zoom(view, 1000.0));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_get_state(view, &state));
    EXPECT_DOUBLE_EQ(NOPEVIEW_MAX_ZOOM, state.zoom);
    EXPECT_EQ(NOPEVIEW_ZOOM_CUSTOM, state.mode);

    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_set_zoom(view, 0.0001));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_get_state(view, &state));
    EXPECT_DOUBLE_EQ(NOPEVIEW_MIN_ZOOM, state.zoom);
    EXPECT_EQ(NOPEVIEW_ZOOM_CUSTOM, state.mode);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_view_destroy(view));
}

TEST_F(DocumentTest, ViewZoomAtKeepsThePointUnderTheCursor)
{
    OpenDocument();

    nopeview_view_t view = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_create(document_, &view));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_set_viewport(view, 800.0, 600.0));

    nopeview_view_state_t before{};
    before.struct_size = static_cast<std::uint32_t>(sizeof(before));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_get_state(view, &before));

    const double cursor_x = 401.0;
    const double cursor_y = 300.0;
    const double image_x = (cursor_x - before.offset_x) / before.zoom;
    const double image_y = (cursor_y - before.offset_y) / before.zoom;

    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_zoom_at(view, 2.0, cursor_x, cursor_y));

    nopeview_view_state_t after{};
    after.struct_size = static_cast<std::uint32_t>(sizeof(after));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_get_state(view, &after));

    EXPECT_DOUBLE_EQ(2.0, after.zoom);
    EXPECT_EQ(NOPEVIEW_ZOOM_CUSTOM, after.mode);
    EXPECT_NEAR(image_x, (cursor_x - after.offset_x) / after.zoom, 1e-9);
    EXPECT_NEAR(image_y, (cursor_y - after.offset_y) / after.zoom, 1e-9);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_view_destroy(view));
}

TEST_F(DocumentTest, ViewPanMovesOffsetsByTheDelta)
{
    OpenDocument();

    nopeview_view_t view = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_create(document_, &view));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_set_viewport(view, 800.0, 600.0));

    nopeview_view_state_t before{};
    before.struct_size = static_cast<std::uint32_t>(sizeof(before));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_get_state(view, &before));

    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_pan(view, 12.0, -7.0));

    nopeview_view_state_t after{};
    after.struct_size = static_cast<std::uint32_t>(sizeof(after));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_get_state(view, &after));

    EXPECT_DOUBLE_EQ(before.offset_x + 12.0, after.offset_x);
    EXPECT_DOUBLE_EQ(before.offset_y - 7.0, after.offset_y);
    EXPECT_DOUBLE_EQ(before.zoom, after.zoom);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_view_destroy(view));
}

TEST_F(DocumentTest, ViewActualFitAndToggleSwitchModes)
{
    OpenDocument();

    nopeview_view_t view = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_create(document_, &view));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_set_viewport(view, 800.0, 600.0));

    nopeview_view_state_t state{};
    state.struct_size = static_cast<std::uint32_t>(sizeof(state));

    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_actual_size(view));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_get_state(view, &state));
    EXPECT_EQ(NOPEVIEW_ZOOM_ACTUAL, state.mode);
    EXPECT_DOUBLE_EQ(1.0, state.zoom);

    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_fit(view));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_get_state(view, &state));
    EXPECT_EQ(NOPEVIEW_ZOOM_FIT, state.mode);
    EXPECT_DOUBLE_EQ(1.0, state.zoom);

    /* Fitted to actual, then back to fit. */
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_toggle_fit_actual(view));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_get_state(view, &state));
    EXPECT_EQ(NOPEVIEW_ZOOM_ACTUAL, state.mode);

    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_toggle_fit_actual(view));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_get_state(view, &state));
    EXPECT_EQ(NOPEVIEW_ZOOM_FIT, state.mode);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_view_destroy(view));
}

TEST_F(DocumentTest, ViewsKeepIndependentState)
{
    OpenDocument();

    nopeview_view_t first = nullptr;
    nopeview_view_t second = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_create(document_, &first));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_create(document_, &second));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_set_viewport(first, 800.0, 600.0));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_set_viewport(second, 800.0, 600.0));

    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_set_zoom(first, 2.0));

    nopeview_view_state_t first_state{};
    first_state.struct_size = static_cast<std::uint32_t>(sizeof(first_state));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_get_state(first, &first_state));
    EXPECT_DOUBLE_EQ(2.0, first_state.zoom);

    nopeview_view_state_t second_state{};
    second_state.struct_size = static_cast<std::uint32_t>(sizeof(second_state));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_get_state(second, &second_state));
    EXPECT_DOUBLE_EQ(1.0, second_state.zoom);
    EXPECT_EQ(NOPEVIEW_ZOOM_FIT, second_state.mode);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_view_destroy(first));
    EXPECT_EQ(NOPEVIEW_OK, nopeview_view_destroy(second));
}

TEST_F(DocumentTest, ViewRejectsInvalidArguments)
{
    OpenDocument();

    nopeview_view_t view = nullptr;
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_view_create(document_, nullptr));

    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_view_set_viewport(nullptr, 10.0, 10.0));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_view_get_state(nullptr, nullptr));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_view_zoom_at(nullptr, 2.0, 0.0, 0.0));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_view_set_zoom(nullptr, 2.0));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_view_pan(nullptr, 1.0, 1.0));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_view_fit(nullptr));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_view_actual_size(nullptr));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_view_toggle_fit_actual(nullptr));

    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_create(document_, &view));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_view_zoom_at(view, 0.0, 0.0, 0.0));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_view_set_zoom(view, 0.0));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_view_set_viewport(view, -1.0, 10.0));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_view_set_viewport(view, 10.0, -1.0));
    EXPECT_EQ(NOPEVIEW_OK, nopeview_view_set_viewport(view, 0.0, 0.0));
    EXPECT_EQ(NOPEVIEW_OK, nopeview_view_destroy(view));
}

TEST_F(DocumentTest, ViewGetStateRejectsUndersizedStructure)
{
    OpenDocument();

    nopeview_view_t view = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_view_create(document_, &view));

    nopeview_view_state_t state{};
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_view_get_state(view, nullptr));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_view_get_state(view, &state));
    state.struct_size = static_cast<std::uint32_t>(sizeof(state)) - 1u;
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_view_get_state(view, &state));

    EXPECT_EQ(NOPEVIEW_OK, nopeview_view_destroy(view));
}

TEST_F(DocumentTest, ViewDestroyNullIsNoOp)
{
    EXPECT_EQ(NOPEVIEW_OK, nopeview_view_destroy(nullptr));
}
