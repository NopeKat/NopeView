#ifndef NOPEVIEW_KERNEL_EVENT_H
#define NOPEVIEW_KERNEL_EVENT_H

/*
 * Double buffered event queue. Producers append under a short lock and post a
 * wake up message; the shell swaps the buffers and drains outside the lock.
 */

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>

#include "kernel_internal.h"

namespace nopeview::kernel
{

    class EventQueue
    {
    public:
        EventQueue() = default;
        ~EventQueue();

        EventQueue(const EventQueue&) = delete;
        EventQueue& operator=(const EventQueue&) = delete;

        void SetWakeupTarget(void* native_window, std::uint32_t message);

        /* Appends one event and wakes the shell; ownership of a document moves here. */
        void Push(const nopeview_event_t& event);

        /* Moves up to capacity events into the caller buffer. */
        std::size_t Poll(nopeview_event_t* events, std::size_t capacity);

        std::size_t Count() const;

    private:
        /* Closes documents that were never handed to the shell. */
        void ReleaseDocuments(std::deque<nopeview_event_t>& events);

        mutable std::mutex mutex_;
        std::deque<nopeview_event_t> incoming_;
        std::deque<nopeview_event_t> draining_;
        void* native_window_ = nullptr;
        std::uint32_t message_ = 0;
    };

} // namespace nopeview::kernel

/*
 * The queue handle keeps the implementation behind a shared_ptr so a worker
 * that is still finishing may push after the shell destroyed its handle.
 */
struct nopeview_event_queue
{
    std::uint32_t magic = nopeview::kernel::kQueueMagic;
    std::shared_ptr<nopeview::kernel::EventQueue> queue;
};

#endif /* NOPEVIEW_KERNEL_EVENT_H */
