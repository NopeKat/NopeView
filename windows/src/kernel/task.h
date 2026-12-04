#ifndef NOPEVIEW_KERNEL_TASK_H
#define NOPEVIEW_KERNEL_TASK_H

/*
 * Fixed worker pool with a priority queue, plus the cooperative cancellation
 * token shared by the decoder. Internal to the kernel, never exposed directly.
 */

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

#include "kernel_internal.h"

namespace nopeview::kernel
{

    /*
     * Cancellation flag plus a condition variable. Tasks copy the shared_ptr, so
     * a token handle may be destroyed while work is still running: the state
     * outlives the handle and the worker simply reads a flag.
     */
    struct CancelState
    {
        std::atomic<bool> cancelled{false};
        std::mutex mutex;
        std::condition_variable signal;
    };

    enum class Priority : std::int32_t
    {
        kLow = NOPEVIEW_PRIORITY_LOW,
        kNormal = NOPEVIEW_PRIORITY_NORMAL,
        kHigh = NOPEVIEW_PRIORITY_HIGH
    };

    class TaskPool
    {
    public:
        explicit TaskPool(std::uint32_t thread_count);
        ~TaskPool();

        TaskPool(const TaskPool&) = delete;
        TaskPool& operator=(const TaskPool&) = delete;

        void Submit(Priority priority, std::function<void()> work);

        /* Drops the queue, wakes the workers and joins them. Idempotent. */
        void Shutdown();

        std::uint32_t ThreadCount() const
        {
            return thread_count_;
        }

        std::uint32_t PendingCount() const;

    private:
        struct Entry
        {
            std::int32_t priority = 0;
            std::uint64_t sequence = 0;
            std::function<void()> work;
        };

        /* Highest priority first, FIFO inside one priority. */
        struct EntryOrder
        {
            bool operator()(const Entry& left, const Entry& right) const
            {
                if (left.priority != right.priority)
                {
                    return left.priority < right.priority;
                }

                return left.sequence > right.sequence;
            }
        };

        void WorkerMain();

        mutable std::mutex mutex_;
        std::condition_variable wakeup_;
        std::priority_queue<Entry, std::vector<Entry>, EntryOrder> queue_;
        std::vector<std::thread> workers_;
        std::uint64_t next_sequence_ = 0;
        std::uint32_t thread_count_ = 0;
        bool stopping_ = false;
    };

} // namespace nopeview::kernel

/* The pool handle: a magic word plus the pool itself. */
struct nopeview_task
{
    explicit nopeview_task(std::uint32_t thread_count) : pool(thread_count)
    {
    }

    std::uint32_t magic = nopeview::kernel::kPoolMagic;
    nopeview::kernel::TaskPool pool;
};

/* The token handle: a magic word plus the shared state and its registry id. */
struct nopeview_cancel_token
{
    std::uint32_t magic = nopeview::kernel::kTokenMagic;
    std::uint64_t image_id = 0;
    std::shared_ptr<nopeview::kernel::CancelState> state;
};

#endif /* NOPEVIEW_KERNEL_TASK_H */
