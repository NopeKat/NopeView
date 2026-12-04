#include "document.h"
#include "event.h"
#include "log.h"
#include "task.h"

#include <algorithm>
#include <iterator>
#include <new>
#include <string>

/*
 * Document lifecycle. Decoding may run inline (nopeview_document_open) or on the
 * pool (nopeview_document_open_async); the asynchronous form reports through the
 * event queue only, never through a callback.
 */

namespace nopeview::kernel
{

    nopeview_document_t CreateDocument(DecodedImage&& image)
    {
        auto* document = new (std::nothrow) nopeview_document(std::move(image));
        return document;
    }

    nopeview_document_t CreateDocument(DecodedAnimation&& animation)
    {
        auto* document = new (std::nothrow) nopeview_document(std::move(animation));
        return document;
    }

    bool IsLiveDocument(const nopeview_document_t document)
    {
        return document != nullptr && document->magic == kDocumentMagic;
    }

    namespace
    {

        bool IsLiveRuntime(const nopeview_runtime_t runtime)
        {
            return runtime != nullptr && runtime->magic == kRuntimeMagic;
        }

        bool IsLiveQueue(const nopeview_event_queue_t queue)
        {
            return queue != nullptr && queue->magic == kQueueMagic && queue->queue != nullptr;
        }

        bool IsLivePool(const nopeview_task_t pool)
        {
            return pool != nullptr && pool->magic == kPoolMagic;
        }

        nopeview_result_t OpenInto(const std::wstring& path,
                                   const std::shared_ptr<CancelState>& cancel,
                                   nopeview_document_t* out_document)
        {
            DecodedAnimation animation;
            const nopeview_result_t result = DecodeAnimationFile(path, cancel, &animation);
            if (result != NOPEVIEW_OK)
            {
                return result;
            }

            nopeview_document_t document = CreateDocument(std::move(animation));
            if (document == nullptr)
            {
                RecordError(NOPEVIEW_ERR_OUT_OF_MEMORY, L"nopeview_document_open: allocation failed");
                return NOPEVIEW_ERR_OUT_OF_MEMORY;
            }

            *out_document = document;
            return NOPEVIEW_OK;
        }

        void PublishResult(const std::shared_ptr<EventQueue>& queue,
                           const std::uint64_t request_id,
                           const nopeview_result_t result,
                           DecodedAnimation* animation)
        {
            nopeview_event_t event{};
            event.request_id = request_id;
            event.result = result;

            if (result == NOPEVIEW_OK && animation != nullptr)
            {
                nopeview_document_t document = CreateDocument(std::move(*animation));
                if (document == nullptr)
                {
                    RecordError(NOPEVIEW_ERR_OUT_OF_MEMORY, L"nopeview_document_open_async: allocation failed");
                    event.type = NOPEVIEW_EVENT_DOCUMENT_FAILED;
                    event.result = NOPEVIEW_ERR_OUT_OF_MEMORY;
                }
                else
                {
                    event.type = NOPEVIEW_EVENT_DOCUMENT_READY;
                    event.document = document;
                    event.width = document->image.width;
                    event.height = document->image.height;
                    event.format = static_cast<std::int32_t>(document->image.format);
                }
            }
            else
            {
                event.type = NOPEVIEW_EVENT_DOCUMENT_FAILED;

                /* The per thread error record is still on this worker thread. */
                const std::wstring& message = LastErrorMessage();
                const std::size_t length = std::min(message.size(), std::size(event.message) - 1);
                std::copy_n(message.c_str(), length, event.message);
                event.message[length] = L'\0';
            }

            if (queue != nullptr)
            {
                queue->Push(event);
            }
        }

    } // namespace

} // namespace nopeview::kernel

extern "C"
{
    nopeview_result_t NOPEVIEW_CALL nopeview_document_open(nopeview_runtime_t runtime,
                                                           const wchar_t* path,
                                                           nopeview_document_t* out_document)
    {
        if (!nopeview::kernel::IsLiveRuntime(runtime) || path == nullptr || out_document == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_document_open: invalid runtime, path or output");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        *out_document = nullptr;

        const std::wstring wide_path(path);
        if (wide_path.empty())
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT, L"nopeview_document_open: the path is empty");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        const nopeview_result_t result = nopeview::kernel::OpenInto(wide_path, nullptr, out_document);
        if (result == NOPEVIEW_OK)
        {
            nopeview::kernel::log::Fields fields;
            fields.Integer("width", (*out_document)->image.width);
            fields.Integer("height", (*out_document)->image.height);
            fields.String("format", nopeview::kernel::FormatName((*out_document)->image.format));
            nopeview::kernel::log::Write(nopeview::kernel::log::Level::kInfo, "document.open", fields);
            nopeview::kernel::ResetError();
        }

        return result;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_document_open_async(nopeview_task_t pool,
                                                                 const wchar_t* path,
                                                                 const int32_t priority,
                                                                 nopeview_cancel_token_t token,
                                                                 nopeview_event_queue_t queue,
                                                                 const uint64_t request_id)
    {
        if (!nopeview::kernel::IsLivePool(pool) || !nopeview::kernel::IsLiveQueue(queue) || path == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_document_open_async: invalid pool, queue or path");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        const std::wstring wide_path(path);
        if (wide_path.empty())
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_document_open_async: the path is empty");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        if (token != nullptr && token->magic != nopeview::kernel::kTokenMagic)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_document_open_async: the token is not live");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        std::shared_ptr<nopeview::kernel::CancelState> cancel;
        if (token != nullptr)
        {
            cancel = token->state;
        }

        std::shared_ptr<nopeview::kernel::EventQueue> event_queue = queue->queue;

        const int32_t clamped_priority = priority < NOPEVIEW_PRIORITY_LOW    ? NOPEVIEW_PRIORITY_LOW
                                         : priority > NOPEVIEW_PRIORITY_HIGH ? NOPEVIEW_PRIORITY_HIGH
                                                                             : priority;
        const auto level = static_cast<nopeview::kernel::Priority>(clamped_priority);

        pool->pool.Submit(level,
                          [wide_path, cancel, event_queue, request_id]
                          {
                              nopeview::kernel::DecodedAnimation animation;
                              const nopeview_result_t result =
                                  nopeview::kernel::DecodeAnimationFile(wide_path, cancel, &animation);

                              nopeview::kernel::log::Fields fields;
                              fields.Integer("request", static_cast<std::int64_t>(request_id));
                              fields.Integer("result", static_cast<std::int64_t>(result));
                              fields.WideString("path", wide_path.c_str());
                              nopeview::kernel::log::Write(result == NOPEVIEW_OK ? nopeview::kernel::log::Level::kInfo
                                                                                 : nopeview::kernel::log::Level::kDebug,
                                                           "document.open_async", fields);

                              nopeview::kernel::PublishResult(event_queue, request_id, result, &animation);
                          });

        nopeview::kernel::log::Fields fields;
        fields.Integer("request", static_cast<std::int64_t>(request_id));
        fields.Integer("priority", clamped_priority);
        nopeview::kernel::log::Write(nopeview::kernel::log::Level::kDebug, "document.queue", fields);

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_document_close(nopeview_document_t document)
    {
        if (document == nullptr)
        {
            return NOPEVIEW_OK;
        }

        if (!nopeview::kernel::IsLiveDocument(document))
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_document_close: handle is not a live document");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        document->magic = 0;
        delete document;

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_document_get_info(nopeview_document_t document,
                                                               nopeview_document_info_t* out_info)
    {
        if (!nopeview::kernel::IsLiveDocument(document) || out_info == nullptr ||
            out_info->struct_size < sizeof(nopeview_document_info_t))
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_document_get_info: invalid handle or structure");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        const nopeview::kernel::DecodedImage& image = document->image;

        out_info->struct_size = sizeof(nopeview_document_info_t);
        out_info->struct_version = NOPEVIEW_DOCUMENT_INFO_STRUCT_VERSION;
        out_info->width = image.width;
        out_info->height = image.height;
        out_info->format = static_cast<std::int32_t>(image.format);
        out_info->orientation = image.orientation;
        out_info->file_size = image.file_size;
        out_info->reserved0 = 0;
        out_info->reserved1 = 0;

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_document_get_image(nopeview_document_t document,
                                                                nopeview_image_t* out_image)
    {
        if (!nopeview::kernel::IsLiveDocument(document) || out_image == nullptr ||
            out_image->struct_size < sizeof(nopeview_image_t))
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_document_get_image: invalid handle or structure");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        const nopeview::kernel::DecodedImage& image = document->image;

        out_image->struct_size = sizeof(nopeview_image_t);
        out_image->struct_version = NOPEVIEW_IMAGE_STRUCT_VERSION;
        out_image->width = image.width;
        out_image->height = image.height;
        out_image->stride = image.stride;
        out_image->pixel_format = NOPEVIEW_PIXEL_FORMAT_BGRA8_PREMULTIPLIED;
        out_image->reserved0 = 0;
        out_image->pixels = image.pixels.data();
        out_image->byte_size = static_cast<std::uint64_t>(image.stride) * image.height;

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_document_open_memory(nopeview_runtime_t runtime,
                                                                  const void* data,
                                                                  const size_t size,
                                                                  nopeview_document_t* out_document)
    {
        if (!nopeview::kernel::IsLiveRuntime(runtime) || data == nullptr || size == 0 || out_document == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_document_open_memory: invalid runtime, buffer or output");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        *out_document = nullptr;

        nopeview::kernel::DecodedImage image;
        const nopeview_result_t result = nopeview::kernel::DecodeMemory(data, size, &image);
        if (result != NOPEVIEW_OK)
        {
            return result;
        }

        nopeview_document_t document = nopeview::kernel::CreateDocument(std::move(image));
        if (document == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_OUT_OF_MEMORY,
                                          L"nopeview_document_open_memory: allocation failed");
            return NOPEVIEW_ERR_OUT_OF_MEMORY;
        }

        nopeview::kernel::log::Fields fields;
        fields.Integer("width", document->image.width);
        fields.Integer("height", document->image.height);
        fields.String("format", nopeview::kernel::FormatName(document->image.format));
        nopeview::kernel::log::Write(nopeview::kernel::log::Level::kInfo, "document.open_memory", fields);

        *out_document = document;
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_document_save_png(nopeview_document_t document, const wchar_t* path)
    {
        if (!nopeview::kernel::IsLiveDocument(document) || path == nullptr || path[0] == L'\0')
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_document_save_png: invalid document or path");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        const nopeview_result_t result = nopeview::kernel::EncodePng(path, document->image);
        if (result == NOPEVIEW_OK)
        {
            nopeview::kernel::log::Fields fields;
            fields.WideString("path", path);
            fields.Integer("width", document->image.width);
            fields.Integer("height", document->image.height);
            nopeview::kernel::log::Write(nopeview::kernel::log::Level::kInfo, "document.save_png", fields);
            nopeview::kernel::ResetError();
        }

        return result;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_document_get_frame_count(nopeview_document_t document, uint32_t* out_count)
    {
        if (!nopeview::kernel::IsLiveDocument(document) || out_count == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_document_get_frame_count: invalid document or output");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        *out_count = document->FrameCount();
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_document_get_frame(nopeview_document_t document,
                                                                const uint32_t index,
                                                                nopeview_image_t* out_image,
                                                                uint32_t* out_delay_ms)
    {
        if (!nopeview::kernel::IsLiveDocument(document) || out_image == nullptr ||
            out_image->struct_size < sizeof(nopeview_image_t) || out_delay_ms == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_document_get_frame: invalid document, structure or output");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        const nopeview::kernel::DecodedImage* frame = document->FrameAt(index);
        if (frame == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_document_get_frame: the frame index is out of range");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        out_image->struct_size = sizeof(nopeview_image_t);
        out_image->struct_version = NOPEVIEW_IMAGE_STRUCT_VERSION;
        out_image->width = frame->width;
        out_image->height = frame->height;
        out_image->stride = frame->stride;
        out_image->pixel_format = NOPEVIEW_PIXEL_FORMAT_BGRA8_PREMULTIPLIED;
        out_image->reserved0 = 0;
        out_image->pixels = frame->pixels.data();
        out_image->byte_size = static_cast<std::uint64_t>(frame->stride) * frame->height;

        *out_delay_ms = index < document->delays.size() ? document->delays[index] : 0;
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }
} // extern "C"
