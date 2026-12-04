#include "event.h"

#include <windows.h>

#include <utility>

/*
 * Event queue implementation. The window handle is only ever used with
 * PostMessageW, which is why the kernel links user32 without knowing anything
 * about the shell.
 */

namespace nopeview::kernel
{

    EventQueue::~EventQueue()
    {
        ReleaseDocuments(incoming_);
        ReleaseDocuments(draining_);
    }

    void EventQueue::ReleaseDocuments(std::deque<nopeview_event_t>& events)
    {
        for (nopeview_event_t& event : events)
        {
            if (event.document != nullptr)
            {
                nopeview_document_close(event.document);
                event.document = nullptr;
            }
        }

        events.clear();
    }

    void EventQueue::SetWakeupTarget(void* native_window, const std::uint32_t message)
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        native_window_ = native_window;
        message_ = message;
    }

    void EventQueue::Push(const nopeview_event_t& event)
    {
        void* target = nullptr;
        std::uint32_t message = 0;

        {
            const std::lock_guard<std::mutex> lock(mutex_);
            incoming_.push_back(event);
            target = native_window_;
            message = message_;
        }

        if (target != nullptr && message != 0)
        {
            PostMessageW(static_cast<HWND>(target), message, 0, 0);
        }
    }

    std::size_t EventQueue::Poll(nopeview_event_t* events, const std::size_t capacity)
    {
        std::size_t written = 0;

        {
            const std::lock_guard<std::mutex> lock(mutex_);

            /* Swap only when the previous batch is exhausted, so order survives. */
            if (draining_.empty())
            {
                draining_.swap(incoming_);
            }

            while (written < capacity && !draining_.empty())
            {
                events[written] = draining_.front();
                draining_.pop_front();
                ++written;
            }
        }

        for (std::size_t index = 0; index < written; ++index)
        {
            events[index].struct_size = static_cast<std::uint32_t>(sizeof(nopeview_event_t));
            events[index].struct_version = NOPEVIEW_EVENT_STRUCT_VERSION;
        }

        return written;
    }

    std::size_t EventQueue::Count() const
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        return incoming_.size() + draining_.size();
    }

} // namespace nopeview::kernel

extern "C"
{
    nopeview_result_t NOPEVIEW_CALL nopeview_event_queue_create(nopeview_event_queue_t* out_queue)
    {
        if (out_queue == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_event_queue_create: out_queue is null");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        *out_queue = nullptr;

        auto* handle = new (std::nothrow) nopeview_event_queue();
        if (handle == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_OUT_OF_MEMORY,
                                          L"nopeview_event_queue_create: allocation failed");
            return NOPEVIEW_ERR_OUT_OF_MEMORY;
        }

        handle->queue = std::make_shared<nopeview::kernel::EventQueue>();
        *out_queue = handle;

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_event_queue_destroy(nopeview_event_queue_t queue)
    {
        if (queue == nullptr)
        {
            return NOPEVIEW_OK;
        }

        if (queue->magic != nopeview::kernel::kQueueMagic)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_event_queue_destroy: handle is not a live queue");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        queue->magic = 0;
        queue->queue.reset();
        delete queue;

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_event_queue_set_wakeup_target(nopeview_event_queue_t queue,
                                                                           void* native_window,
                                                                           const uint32_t message)
    {
        if (queue == nullptr || queue->magic != nopeview::kernel::kQueueMagic || queue->queue == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_event_queue_set_wakeup_target: invalid queue");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        queue->queue->SetWakeupTarget(native_window, message);
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_event_queue_poll(nopeview_event_queue_t queue,
                                                              nopeview_event_t* events,
                                                              const size_t capacity,
                                                              size_t* out_count)
    {
        if (queue == nullptr || queue->magic != nopeview::kernel::kQueueMagic || queue->queue == nullptr ||
            events == nullptr || capacity == 0 || out_count == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_event_queue_poll: invalid argument");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        *out_count = queue->queue->Poll(events, capacity);
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_event_queue_get_count(nopeview_event_queue_t queue, size_t* out_count)
    {
        if (queue == nullptr || queue->magic != nopeview::kernel::kQueueMagic || queue->queue == nullptr ||
            out_count == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_event_queue_get_count: invalid argument");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        *out_count = queue->queue->Count();
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }
} // extern "C"
