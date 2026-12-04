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
