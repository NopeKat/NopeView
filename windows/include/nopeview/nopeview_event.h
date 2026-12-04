#ifndef NOPEVIEW_NOPEVIEW_EVENT_H
#define NOPEVIEW_NOPEVIEW_EVENT_H

/*
 * Event queue between the kernel and the shell.
 *
 * Producers only append; the shell drains on its own thread and never blocks a
 * worker. Enqueuing posts a private window message so the shell wakes up without
 * polling on a timer. Events are exchanged through two buffers, so the producer
 * lock is held for the length of a push, not a decode.
 */

#include <stdint.h>

#include "nopeview/nopeview.h"
#include "nopeview/nopeview_export.h"
#include "nopeview/nopeview_result.h"

NOPEVIEW_EXTERN_C_BEGIN

#pragma pack(push, 8)

typedef enum nopeview_event_type
{
    NOPEVIEW_EVENT_NONE = 0,
    /* A document finished decoding; document carries the handle, owned by the caller. */
    NOPEVIEW_EVENT_DOCUMENT_READY = 1,
    /* A document failed or was cancelled; result carries the code, document is null. */
    NOPEVIEW_EVENT_DOCUMENT_FAILED = 2,
    /* The watched directory changed; the shell rescans the catalog (#0046). */
    NOPEVIEW_EVENT_CATALOG_CHANGED = 3,
    /* A thumbnail is cached; item_id and item_index identify it. */
    NOPEVIEW_EVENT_CATALOG_THUMBNAIL_READY = 4,
    /* A thumbnail could not be decoded; the entry is marked broken (#0037). */
    NOPEVIEW_EVENT_CATALOG_THUMBNAIL_FAILED = 5
} nopeview_event_type_t;

/*
 * One queued notification. The kernel fills struct_size and struct_version when
 * an event is handed out, so the shell only has to zero the array it passes in.
 */
typedef struct nopeview_event
{
    uint32_t struct_size;
    uint32_t struct_version;
    int32_t type; /* nopeview_event_type_t */
    uint32_t reserved0;
    uint64_t request_id; /* Echo of the id passed to an asynchronous call. */
    int32_t result;      /* nopeview_result_t of the finished operation. */
    uint32_t width;
    uint32_t height;
    int32_t format; /* nopeview_image_format_t of the decoded document. */
    uint32_t reserved1;
    nopeview_document_t document; /* Owned by the caller when type is DOCUMENT_READY. */
    /* Reason of a failure, filled by the worker thread that hit it. */
    wchar_t message[256];
    /* Catalog events: the thumbnail id and the entry index that produced it. */
    uint64_t item_id;
    uint32_t item_index;
    uint32_t reserved2;
} nopeview_event_t;

#pragma pack(pop)

#define NOPEVIEW_EVENT_STRUCT_VERSION 2u

/* Creates an event queue. The caller owns the handle. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_event_queue_create(nopeview_event_queue_t* out_queue);

/*
 * Releases a queue. Documents still sitting in it are closed, so a shell that
 * tears down mid-load does not leak them.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_event_queue_destroy(nopeview_event_queue_t queue);

/*
 * Sets the window and message the queue posts to when it becomes non-empty.
 * native_window is an HWND; passing NULL stops the wake ups. The kernel never
 * includes the shell headers, it only posts a message number the shell chose.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_event_queue_set_wakeup_target(nopeview_event_queue_t queue,
                                                                                    void* native_window,
                                                                                    uint32_t message);

/*
 * Copies up to capacity events into events and reports how many were written.
 * The oldest events come first; what does not fit stays queued for the next
 * call. capacity must be at least one.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_event_queue_poll(nopeview_event_queue_t queue,
                                                                       nopeview_event_t* events,
                                                                       size_t capacity,
                                                                       size_t* out_count);

/* Reports how many events are waiting to be drained. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_event_queue_get_count(nopeview_event_queue_t queue,
                                                                            size_t* out_count);

NOPEVIEW_EXTERN_C_END

#endif /* NOPEVIEW_NOPEVIEW_EVENT_H */
