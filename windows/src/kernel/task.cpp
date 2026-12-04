#include "task.h"
#include "log.h"

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <unordered_map>
#include <utility>

/*
 * Task pool, cooperative cancellation and the id registry that backs
 * nopeview_cancel_image(). Everything here is thread safe.
 */

namespace nopeview::kernel
{
    namespace
    {

        /* Keep the default pool from oversubscribing a 128 core machine. */
        constexpr std::uint32_t kMaxDefaultThreads = 32;

        std::uint32_t DefaultThreadCount()
        {
            const std::uint32_t cores = std::thread::hardware_concurrency();
            if (cores == 0)
            {
                return 1;
            }

            return std::min(cores, kMaxDefaultThreads);
        }

        /* image id -> token, so cancel_image() can reach a token the shell owns. */
        struct Registry
        {
            std::mutex mutex;
            std::unordered_map<std::uint64_t, nopeview_cancel_token_t> tokens;
        };

        Registry& GetRegistry()
        {
            static Registry registry;
            return registry;
        }

        void RequestCancel(const nopeview_cancel_token_t token)
        {
            if (token == nullptr || token->magic != kTokenMagic || token->state == nullptr)
            {
                return;
            }

            {
                const std::lock_guard<std::mutex> lock(token->state->mutex);
                token->state->cancelled.store(true, std::memory_order_release);
            }

            token->state->signal.notify_all();
        }

        bool IsLivePool(const nopeview_task_t pool)
        {
            return pool != nullptr && pool->magic == kPoolMagic;
        }

    } // namespace

    TaskPool::TaskPool(const std::uint32_t thread_count)
    {
        thread_count_ = thread_count == 0 ? DefaultThreadCount() : std::min(thread_count, kMaxDefaultThreads);

        workers_.reserve(thread_count_);
        for (std::uint32_t index = 0; index < thread_count_; ++index)
        {
            workers_.emplace_back(
                [this]
                {
                    WorkerMain();
                });
        }
    }

    TaskPool::~TaskPool()
    {
        Shutdown();
    }

    void TaskPool::Submit(const Priority priority, std::function<void()> work)
    {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_)
            {
                return;
            }

            queue_.push(Entry{static_cast<std::int32_t>(priority), next_sequence_++, std::move(work)});
        }

        wakeup_.notify_one();
    }

    void TaskPool::Shutdown()
    {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_)
            {
                return;
            }

            stopping_ = true;

            /* Dropping the queue releases the captured tasks before the join. */
            while (!queue_.empty())
            {
                queue_.pop();
            }
        }

        wakeup_.notify_all();

        for (std::thread& worker : workers_)
        {
            if (worker.joinable())
            {
                worker.join();
            }
        }
    }

    std::uint32_t TaskPool::PendingCount() const
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<std::uint32_t>(queue_.size());
    }

    void TaskPool::WorkerMain()
    {
        /* WIC is apartment aware; every worker owns its own MTA apartment. */
        const HRESULT com_result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

        for (;;)
        {
            Entry entry;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wakeup_.wait(lock,
                             [this]
                             {
                                 return stopping_ || !queue_.empty();
                             });

                if (stopping_)
                {
                    break;
                }

                entry = queue_.top();
                queue_.pop();
            }

            entry.work();
        }

        if (SUCCEEDED(com_result))
        {
            CoUninitialize();
        }
    }

} // namespace nopeview::kernel

extern "C"
{
    nopeview_result_t NOPEVIEW_CALL nopeview_task_pool_create(const uint32_t thread_count, nopeview_task_t* out_pool)
    {
        if (out_pool == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_task_pool_create: out_pool is null");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        *out_pool = nullptr;

        auto* pool = new (std::nothrow) nopeview_task(thread_count);
        if (pool == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_OUT_OF_MEMORY, L"nopeview_task_pool_create: allocation failed");
            return NOPEVIEW_ERR_OUT_OF_MEMORY;
        }

        if (pool->pool.ThreadCount() == 0)
        {
            delete pool;
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INTERNAL,
                                          L"nopeview_task_pool_create: no worker thread started");
            return NOPEVIEW_ERR_INTERNAL;
        }

        nopeview::kernel::log::Fields fields;
        fields.Integer("threads", pool->pool.ThreadCount());
        nopeview::kernel::log::Write(nopeview::kernel::log::Level::kInfo, "task.pool.create", fields);

        *out_pool = pool;
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_task_pool_destroy(nopeview_task_t pool)
    {
        if (pool == nullptr)
        {
            return NOPEVIEW_OK;
        }

        if (!nopeview::kernel::IsLivePool(pool))
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_task_pool_destroy: handle is not a live pool");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        pool->magic = 0;
        pool->pool.Shutdown();
        delete pool;

        nopeview::kernel::log::Write(nopeview::kernel::log::Level::kInfo, "task.pool.destroy");
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_task_pool_get_thread_count(nopeview_task_t pool, uint32_t* out_count)
    {
        if (out_count == nullptr || !nopeview::kernel::IsLivePool(pool))
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_task_pool_get_thread_count: invalid argument");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        *out_count = pool->pool.ThreadCount();
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_task_pool_get_pending_count(nopeview_task_t pool, uint32_t* out_count)
    {
        if (out_count == nullptr || !nopeview::kernel::IsLivePool(pool))
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_task_pool_get_pending_count: invalid argument");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        *out_count = pool->pool.PendingCount();
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_cancel_token_create(const uint64_t image_id,
                                                                 nopeview_cancel_token_t* out_token)
    {
        if (out_token == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_cancel_token_create: out_token is null");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        *out_token = nullptr;

        auto* token = new (std::nothrow) nopeview_cancel_token();
        if (token == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_OUT_OF_MEMORY,
                                          L"nopeview_cancel_token_create: allocation failed");
            return NOPEVIEW_ERR_OUT_OF_MEMORY;
        }

        token->image_id = image_id;
        token->state = std::make_shared<nopeview::kernel::CancelState>();

        if (image_id != 0)
        {
            const std::lock_guard<std::mutex> lock(nopeview::kernel::GetRegistry().mutex);
            nopeview::kernel::GetRegistry().tokens[image_id] = token;
        }

        *out_token = token;
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_cancel_token_destroy(nopeview_cancel_token_t token)
    {
        if (token == nullptr)
        {
            return NOPEVIEW_OK;
        }

        if (token->magic != nopeview::kernel::kTokenMagic)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_cancel_token_destroy: handle is not a live token");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        if (token->image_id != 0)
        {
            const std::lock_guard<std::mutex> lock(nopeview::kernel::GetRegistry().mutex);
            auto& tokens = nopeview::kernel::GetRegistry().tokens;
            const auto entry = tokens.find(token->image_id);
            if (entry != tokens.end() && entry->second == token)
            {
                tokens.erase(entry);
            }
        }

        token->magic = 0;
        delete token;

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_cancel_token_cancel(nopeview_cancel_token_t token)
    {
        if (token == nullptr || token->magic != nopeview::kernel::kTokenMagic)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_cancel_token_cancel: handle is not a live token");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        nopeview::kernel::RequestCancel(token);
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_cancel_token_is_cancelled(nopeview_cancel_token_t token,
                                                                       int32_t* out_cancelled)
    {
        if (token == nullptr || token->magic != nopeview::kernel::kTokenMagic || out_cancelled == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_cancel_token_is_cancelled: invalid argument");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        *out_cancelled = token->state->cancelled.load(std::memory_order_acquire) ? 1 : 0;
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_cancel_image(const uint64_t image_id)
    {
        if (image_id == 0)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_cancel_image: image_id must not be zero");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        nopeview_cancel_token_t token = nullptr;
        {
            const std::lock_guard<std::mutex> lock(nopeview::kernel::GetRegistry().mutex);
            const auto entry = nopeview::kernel::GetRegistry().tokens.find(image_id);
            if (entry != nopeview::kernel::GetRegistry().tokens.end())
            {
                token = entry->second;
            }
        }

        nopeview::kernel::RequestCancel(token);
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_cancel_all(void)
    {
        std::vector<nopeview_cancel_token_t> tokens;
        {
            const std::lock_guard<std::mutex> lock(nopeview::kernel::GetRegistry().mutex);
            tokens.reserve(nopeview::kernel::GetRegistry().tokens.size());
            for (const auto& entry : nopeview::kernel::GetRegistry().tokens)
            {
                tokens.push_back(entry.second);
            }
        }

        for (const nopeview_cancel_token_t token : tokens)
        {
            nopeview::kernel::RequestCancel(token);
        }

        if (!tokens.empty())
        {
            nopeview::kernel::log::Fields fields;
            fields.Integer("cancelled", static_cast<std::int64_t>(tokens.size()));
            nopeview::kernel::log::Write(nopeview::kernel::log::Level::kInfo, "task.cancel_all", fields);
        }

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }
} // extern "C"
