#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <latch>
#include <mutex>
#include <thread>
#include <vector>

#include "event.h"
#include "nopeview/nopeview.h"
#include "task.h"

/*
 * P1 concurrency tests: pool sizing, priority order, cooperative cancellation and
 * the ordering/capacity behaviour of the event queue.
 */

namespace
{

    using namespace std::chrono_literals;

} // namespace

TEST(NopeViewAsync, PoolReportsItsThreadCount)
{
    nopeview_task_t pool = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_task_pool_create(3, &pool));

    std::uint32_t threads = 0;
    EXPECT_EQ(NOPEVIEW_OK, nopeview_task_pool_get_thread_count(pool, &threads));
    EXPECT_EQ(3u, threads);

    std::uint32_t pending = 99;
    EXPECT_EQ(NOPEVIEW_OK, nopeview_task_pool_get_pending_count(pool, &pending));
    EXPECT_EQ(0u, pending);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_task_pool_destroy(pool));
}

TEST(NopeViewAsync, HighPriorityJumpsAheadOfQueuedWork)
{
    nopeview::kernel::TaskPool pool(1);

    std::latch blocker_started(1);
    std::latch release_blocker(1);
    std::latch finished(2);

    std::mutex order_mutex;
    std::vector<int> order;

    pool.Submit(nopeview::kernel::Priority::kNormal,
                [&]
                {
                    blocker_started.count_down();
                    release_blocker.wait();
                });

    blocker_started.wait();

    /* Both are queued behind the blocker; the high one must come out first. */
    pool.Submit(nopeview::kernel::Priority::kLow,
                [&]
                {
                    {
                        const std::lock_guard<std::mutex> lock(order_mutex);
                        order.push_back(1);
                    }
                    finished.count_down();
                });

    pool.Submit(nopeview::kernel::Priority::kHigh,
                [&]
                {
                    {
                        const std::lock_guard<std::mutex> lock(order_mutex);
                        order.push_back(2);
                    }
                    finished.count_down();
                });

    release_blocker.count_down();
    finished.wait();

    ASSERT_EQ(2u, order.size());
    EXPECT_EQ(2, order[0]);
    EXPECT_EQ(1, order[1]);

    pool.Shutdown();
}

TEST(NopeViewAsync, CancelTokenReportsItsFlag)
{
    nopeview_cancel_token_t token = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_create(0, &token));

    std::int32_t cancelled = 1;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_is_cancelled(token, &cancelled));
    EXPECT_EQ(0, cancelled);

    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_cancel(token));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_is_cancelled(token, &cancelled));
    EXPECT_EQ(1, cancelled);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_cancel_token_destroy(token));
}

TEST(NopeViewAsync, CancelImageReachesTheRegisteredToken)
{
    constexpr std::uint64_t kImageId = 4242;

    nopeview_cancel_token_t token = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_create(kImageId, &token));

    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_image(kImageId));

    std::int32_t cancelled = 0;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_is_cancelled(token, &cancelled));
    EXPECT_EQ(1, cancelled);

    /* An unknown id is a no-op, not an error. */
    EXPECT_EQ(NOPEVIEW_OK, nopeview_cancel_image(kImageId + 1));

    EXPECT_EQ(NOPEVIEW_OK, nopeview_cancel_token_destroy(token));
}

TEST(NopeViewAsync, CancelAllReachesEveryRegisteredToken)
{
    nopeview_cancel_token_t first = nullptr;
    nopeview_cancel_token_t second = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_create(9001, &first));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_create(9002, &second));

    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_all());

    std::int32_t first_cancelled = 0;
    std::int32_t second_cancelled = 0;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_is_cancelled(first, &first_cancelled));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_is_cancelled(second, &second_cancelled));
    EXPECT_EQ(1, first_cancelled);
    EXPECT_EQ(1, second_cancelled);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_cancel_token_destroy(first));
    EXPECT_EQ(NOPEVIEW_OK, nopeview_cancel_token_destroy(second));
}

TEST(NopeViewAsync, EventQueueKeepsOrderAcrossPolls)
{
    nopeview_event_queue_t queue = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_create(&queue));

    for (std::uint64_t id = 1; id <= 3; ++id)
    {
        nopeview_event_t event{};
        event.type = NOPEVIEW_EVENT_DOCUMENT_FAILED;
        event.request_id = id;
        event.result = NOPEVIEW_ERR_DECODE;
        queue->queue->Push(event);
    }

    std::size_t pending = 0;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_get_count(queue, &pending));
    EXPECT_EQ(3u, pending);

    nopeview_event_t first_batch[2] = {};
    std::size_t count = 0;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_poll(queue, first_batch, 2, &count));
    ASSERT_EQ(2u, count);
    EXPECT_EQ(1u, first_batch[0].request_id);
    EXPECT_EQ(2u, first_batch[1].request_id);
    EXPECT_EQ(sizeof(nopeview_event_t), first_batch[0].struct_size);
    EXPECT_EQ(NOPEVIEW_EVENT_STRUCT_VERSION, first_batch[0].struct_version);

    nopeview_event_t second_batch[2] = {};
    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_poll(queue, second_batch, 2, &count));
    ASSERT_EQ(1u, count);
    EXPECT_EQ(3u, second_batch[0].request_id);

    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_poll(queue, second_batch, 2, &count));
    EXPECT_EQ(0u, count);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_event_queue_destroy(queue));
}

TEST(NopeViewAsync, ShutdownDrainsTheQueueAndIsIdempotent)
{
    nopeview::kernel::TaskPool pool(1);

    pool.Submit(nopeview::kernel::Priority::kNormal,
                []
                {
                    std::this_thread::sleep_for(2ms);
                });
    for (int index = 0; index < 32; ++index)
    {
        pool.Submit(nopeview::kernel::Priority::kNormal,
                    []
                    {
                    });
    }

    pool.Shutdown();
    EXPECT_EQ(0u, pool.PendingCount());

    /* A second shutdown must not touch the joined threads again. */
    pool.Shutdown();
    EXPECT_EQ(0u, pool.PendingCount());
}

TEST(NopeViewAsync, PoolCreateRejectsNullOutput)
{
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_task_pool_create(1, nullptr));
}

TEST(NopeViewAsync, PoolDefaultsToALogicalProcessorBoundedSize)
{
    nopeview_task_t pool = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_task_pool_create(0, &pool));

    std::uint32_t threads = 0;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_task_pool_get_thread_count(pool, &threads));
    EXPECT_GE(threads, 1u);
    EXPECT_LE(threads, 32u);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_task_pool_destroy(pool));
}

TEST(NopeViewAsync, PoolClampsOversizedThreadCount)
{
    nopeview_task_t pool = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_task_pool_create(1000, &pool));

    std::uint32_t threads = 0;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_task_pool_get_thread_count(pool, &threads));
    EXPECT_EQ(32u, threads);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_task_pool_destroy(pool));
}

TEST(NopeViewAsync, PoolCountQueriesRejectNullArguments)
{
    nopeview_task_t pool = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_task_pool_create(1, &pool));

    std::uint32_t value = 0;
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_task_pool_get_thread_count(pool, nullptr));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_task_pool_get_pending_count(pool, nullptr));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_task_pool_get_thread_count(nullptr, &value));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_task_pool_get_pending_count(nullptr, &value));

    EXPECT_EQ(NOPEVIEW_OK, nopeview_task_pool_destroy(pool));
}

TEST(NopeViewAsync, SamePriorityTasksKeepSubmissionOrder)
{
    nopeview::kernel::TaskPool pool(1);

    std::latch blocker_started(1);
    std::latch release_blocker(1);
    std::latch finished(3);

    std::mutex order_mutex;
    std::vector<int> order;

    pool.Submit(nopeview::kernel::Priority::kNormal,
                [&]
                {
                    blocker_started.count_down();
                    release_blocker.wait();
                });
    blocker_started.wait();

    for (int index = 1; index <= 3; ++index)
    {
        pool.Submit(nopeview::kernel::Priority::kNormal,
                    [&, index]
                    {
                        {
                            const std::lock_guard<std::mutex> lock(order_mutex);
                            order.push_back(index);
                        }
                        finished.count_down();
                    });
    }

    release_blocker.count_down();
    finished.wait();

    ASSERT_EQ(3u, order.size());
    EXPECT_EQ(1, order[0]);
    EXPECT_EQ(2, order[1]);
    EXPECT_EQ(3, order[2]);

    pool.Shutdown();
}

TEST(NopeViewAsync, PendingCountReportsQueuedWorkBehindARunningTask)
{
    nopeview::kernel::TaskPool pool(1);

    std::latch blocker_started(1);
    std::latch release_blocker(1);
    std::latch finished(5);

    pool.Submit(nopeview::kernel::Priority::kNormal,
                [&]
                {
                    blocker_started.count_down();
                    release_blocker.wait();
                });
    blocker_started.wait();

    for (int index = 0; index < 5; ++index)
    {
        pool.Submit(nopeview::kernel::Priority::kNormal,
                    [&]
                    {
                        finished.count_down();
                    });
    }

    EXPECT_EQ(5u, pool.PendingCount());

    release_blocker.count_down();
    finished.wait();

    pool.Shutdown();
    EXPECT_EQ(0u, pool.PendingCount());
}

TEST(NopeViewAsync, SubmitAfterShutdownIsDropped)
{
    nopeview::kernel::TaskPool pool(1);
    pool.Shutdown();

    std::atomic<int> runs{0};
    pool.Submit(nopeview::kernel::Priority::kHigh,
                [&]
                {
                    runs.fetch_add(1);
                });

    EXPECT_EQ(0, runs.load());
    EXPECT_EQ(0u, pool.PendingCount());
}

TEST(NopeViewAsync, CancelTokenCreateRejectsNullOutput)
{
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_cancel_token_create(1, nullptr));
}

TEST(NopeViewAsync, CancelTokenOperationsRejectNullArguments)
{
    nopeview_cancel_token_t token = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_create(1, &token));

    int32_t cancelled = 0;
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_cancel_token_is_cancelled(nullptr, &cancelled));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_cancel_token_is_cancelled(token, nullptr));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_cancel_token_cancel(nullptr));

    EXPECT_EQ(NOPEVIEW_OK, nopeview_cancel_token_destroy(token));
}

TEST(NopeViewAsync, CancelIsIdempotent)
{
    nopeview_cancel_token_t token = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_create(0, &token));

    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_cancel(token));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_cancel(token));

    int32_t cancelled = 0;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_is_cancelled(token, &cancelled));
    EXPECT_EQ(1, cancelled);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_cancel_token_destroy(token));
}

TEST(NopeViewAsync, CancelImageRejectsZeroId)
{
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_cancel_image(0));
}

TEST(NopeViewAsync, AnonymousTokenIsNotReachedByCancelAll)
{
    nopeview_cancel_token_t token = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_create(0, &token));

    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_all());

    int32_t cancelled = 1;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_cancel_token_is_cancelled(token, &cancelled));
    EXPECT_EQ(0, cancelled);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_cancel_token_destroy(token));
}

TEST(NopeViewAsync, EventQueueRejectsInvalidArguments)
{
    nopeview_event_queue_t queue = nullptr;
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_event_queue_create(nullptr));
    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_create(&queue));

    nopeview_event_t event{};
    std::size_t count = 0;
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_event_queue_poll(queue, nullptr, 1, &count));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_event_queue_poll(queue, &event, 0, &count));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_event_queue_poll(queue, &event, 1, nullptr));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_event_queue_get_count(queue, nullptr));
    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_event_queue_set_wakeup_target(nullptr, nullptr, 0));

    EXPECT_EQ(NOPEVIEW_OK, nopeview_event_queue_destroy(queue));
}

TEST(NopeViewAsync, EventQueueAcceptsNullWakeupTarget)
{
    nopeview_event_queue_t queue = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_create(&queue));
    EXPECT_EQ(NOPEVIEW_OK, nopeview_event_queue_set_wakeup_target(queue, nullptr, 0));
    EXPECT_EQ(NOPEVIEW_OK, nopeview_event_queue_destroy(queue));
}

TEST(NopeViewAsync, EventQueueKeepsOrderAcrossALargeBacklog)
{
    nopeview_event_queue_t queue = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_create(&queue));

    constexpr std::uint64_t kEventCount = 500;
    for (std::uint64_t id = 1; id <= kEventCount; ++id)
    {
        nopeview_event_t event{};
        event.type = NOPEVIEW_EVENT_DOCUMENT_FAILED;
        event.request_id = id;
        event.result = NOPEVIEW_ERR_DECODE;
        queue->queue->Push(event);
    }

    std::vector<nopeview_event_t> batch(37);
    std::uint64_t expected = 1;
    std::size_t received = 0;
    for (;;)
    {
        std::size_t count = 0;
        ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_poll(queue, batch.data(), batch.size(), &count));
        if (count == 0)
        {
            break;
        }

        for (std::size_t index = 0; index < count; ++index)
        {
            EXPECT_EQ(expected, batch[index].request_id);
            ++expected;
            ++received;
        }
    }

    EXPECT_EQ(static_cast<std::size_t>(kEventCount), received);
    EXPECT_EQ(NOPEVIEW_OK, nopeview_event_queue_destroy(queue));
}

TEST(NopeViewAsync, EventQueuePollStampsStructureHeader)
{
    nopeview_event_queue_t queue = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_create(&queue));

    nopeview_event_t event{};
    event.type = NOPEVIEW_EVENT_DOCUMENT_FAILED;
    event.request_id = 42;
    event.result = NOPEVIEW_ERR_DECODE;
    queue->queue->Push(event);

    nopeview_event_t polled{};
    std::size_t count = 0;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_poll(queue, &polled, 1, &count));
    ASSERT_EQ(1u, count);
    EXPECT_EQ(sizeof(nopeview_event_t), polled.struct_size);
    EXPECT_EQ(NOPEVIEW_EVENT_STRUCT_VERSION, polled.struct_version);
    EXPECT_EQ(42u, polled.request_id);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_event_queue_destroy(queue));
}

TEST(NopeViewAsync, EventQueueCountCoversBothBuffers)
{
    nopeview_event_queue_t queue = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_create(&queue));

    auto push = [&](std::uint64_t id)
    {
        nopeview_event_t event{};
        event.type = NOPEVIEW_EVENT_DOCUMENT_FAILED;
        event.request_id = id;
        queue->queue->Push(event);
    };

    push(1);
    push(2);
    push(3);

    nopeview_event_t first{};
    std::size_t count = 0;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_poll(queue, &first, 1, &count));
    ASSERT_EQ(1u, count);
    EXPECT_EQ(1u, first.request_id);

    std::size_t pending = 0;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_get_count(queue, &pending));
    EXPECT_EQ(2u, pending);

    /* New arrivals wait in the incoming buffer while the draining one is still live. */
    push(4);
    push(5);
    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_get_count(queue, &pending));
    EXPECT_EQ(4u, pending);

    nopeview_event_t batch[4] = {};
    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_poll(queue, batch, 4, &count));
    ASSERT_EQ(2u, count);
    EXPECT_EQ(2u, batch[0].request_id);
    EXPECT_EQ(3u, batch[1].request_id);

    ASSERT_EQ(NOPEVIEW_OK, nopeview_event_queue_poll(queue, batch, 4, &count));
    ASSERT_EQ(2u, count);
    EXPECT_EQ(4u, batch[0].request_id);
    EXPECT_EQ(5u, batch[1].request_id);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_event_queue_destroy(queue));
}
