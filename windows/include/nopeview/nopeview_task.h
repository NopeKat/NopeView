#ifndef NOPEVIEW_NOPEVIEW_TASK_H
#define NOPEVIEW_NOPEVIEW_TASK_H

/*
 * Task pool and cooperative cancellation.
 *
 * Decoding runs on a fixed pool of worker threads with a priority queue: the
 * image the user is looking at is submitted at high priority and jumps ahead of
 * lower priority work such as preloading. Cancellation is cooperative, so a
 * worker checks a token between steps and gives up early.
 *
 * No callback ever crosses this boundary: completion is reported through the
 * event queue in nopeview_event.h.
 */

#include <stdint.h>

#include "nopeview/nopeview.h"
#include "nopeview/nopeview_export.h"
#include "nopeview/nopeview_result.h"

NOPEVIEW_EXTERN_C_BEGIN

#pragma pack(push, 8)

/* Priority levels of the task queue; higher values run first. */
typedef enum nopeview_task_priority
{
    NOPEVIEW_PRIORITY_LOW = 0,
    NOPEVIEW_PRIORITY_NORMAL = 1,
    NOPEVIEW_PRIORITY_HIGH = 2
} nopeview_task_priority_t;

#pragma pack(pop)

/*
 * Creates a task pool. thread_count == 0 sizes the pool to the number of
 * logical processors, which is the documented default. The caller owns the
 * handle and must pass it to nopeview_task_pool_destroy().
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_task_pool_create(uint32_t thread_count,
                                                                       nopeview_task_t* out_pool);

/*
 * Cancels every queued task, waits for the running ones and joins all worker
 * threads. Safe to call once per handle; the handle is invalid afterwards.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_task_pool_destroy(nopeview_task_t pool);

/* Reports how many worker threads the pool owns. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_task_pool_get_thread_count(nopeview_task_t pool,
                                                                                 uint32_t* out_count);

/* Reports how many tasks are queued and not yet started. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_task_pool_get_pending_count(nopeview_task_t pool,
                                                                                  uint32_t* out_count);

/*
 * Creates a cancellation token. image_id may be zero for an anonymous token;
 * a non-zero id registers the token so nopeview_cancel_image() and
 * nopeview_cancel_all() can reach it. The caller owns the handle.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_cancel_token_create(uint64_t image_id,
                                                                          nopeview_cancel_token_t* out_token);

/* Releases a token. Tasks that still hold it keep the shared state alive. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_cancel_token_destroy(nopeview_cancel_token_t token);

/* Requests cancellation and wakes every waiter on the token. Idempotent. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_cancel_token_cancel(nopeview_cancel_token_t token);

/* Writes non-zero when cancellation has been requested. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_cancel_token_is_cancelled(nopeview_cancel_token_t token,
                                                                                int32_t* out_cancelled);

/* Cancels the token registered under image_id; unknown ids are ignored. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_cancel_image(uint64_t image_id);

/* Cancels every registered token, used when the window closes or the user quits. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_cancel_all(void);

NOPEVIEW_EXTERN_C_END

#endif /* NOPEVIEW_NOPEVIEW_TASK_H */
