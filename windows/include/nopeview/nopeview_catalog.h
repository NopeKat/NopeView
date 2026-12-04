#ifndef NOPEVIEW_NOPEVIEW_CATALOG_H
#define NOPEVIEW_NOPEVIEW_CATALOG_H

/*
 * Catalog handle: the image files of one directory, their order, the directory
 * watcher and the thumbnail cache.
 *
 * The catalog owns the entries. The shell takes a snapshot through the getters
 * and never keeps a name or path pointer past the call. Thumbnails are produced
 * on the shared task pool at low priority, so opening a directory shows the list
 * first and fills the pictures in afterwards (#0113). The cache is memory first,
 * disk second (#0014).
 */

#include <stdint.h>

#include "nopeview/nopeview.h"
#include "nopeview/nopeview_export.h"
#include "nopeview/nopeview_result.h"

NOPEVIEW_EXTERN_C_BEGIN

#pragma pack(push, 8)

/* What the scan covers (#0036). */
typedef enum nopeview_catalog_scope
{
    NOPEVIEW_CATALOG_CURRENT_DIRECTORY = 0,
    NOPEVIEW_CATALOG_RECURSIVE = 1
} nopeview_catalog_scope_t;

/* Entry order (#0035): name ascending, time newest first, size largest first. */
typedef enum nopeview_catalog_sort
{
    NOPEVIEW_CATALOG_SORT_NAME = 0,
    NOPEVIEW_CATALOG_SORT_TIME = 1,
    NOPEVIEW_CATALOG_SORT_SIZE = 2
} nopeview_catalog_sort_t;

/* Flags of one entry. */
typedef enum nopeview_catalog_entry_flags
{
    NOPEVIEW_CATALOG_ENTRY_HIDDEN = 1u << 0,
    NOPEVIEW_CATALOG_ENTRY_LINK = 1u << 1,
    NOPEVIEW_CATALOG_ENTRY_BROKEN = 1u << 2
} nopeview_catalog_entry_flags_t;

typedef struct nopeview_catalog_options
{
    uint32_t struct_size;
    uint32_t struct_version;
    int32_t scope;       /* nopeview_catalog_scope_t */
    int32_t sort;        /* nopeview_catalog_sort_t */
    int32_t show_hidden; /* Zero skips hidden files (#0111). */
    int32_t reserved0;
    uint32_t thumbnail_size; /* Longest thumbnail edge; zero uses 128. */
    uint32_t reserved1;
    uint64_t memory_cache_bytes; /* Zero picks a share of physical memory. */
    uint64_t disk_cache_bytes;   /* Zero picks 256 MiB. */
} nopeview_catalog_options_t;

#define NOPEVIEW_CATALOG_OPTIONS_STRUCT_VERSION 1u

typedef struct nopeview_catalog_entry
{
    uint32_t struct_size;
    uint32_t struct_version;
    uint32_t flags;       /* nopeview_catalog_entry_flags_t */
    uint32_t name_length; /* Characters without the terminator. */
    uint32_t path_length;
    uint32_t reserved0;
    uint64_t file_size;
    uint64_t modified_time; /* FILETIME ticks, UTC. */
    int32_t format;         /* nopeview_image_format_t */
    uint32_t reserved1;
} nopeview_catalog_entry_t;

#define NOPEVIEW_CATALOG_ENTRY_STRUCT_VERSION 1u

#pragma pack(pop)

/*
 * Creates a catalog bound to a live runtime. The caller owns the handle and must
 * pass it to nopeview_catalog_destroy().
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_catalog_create(nopeview_runtime_t runtime,
                                                                     nopeview_catalog_t* out_catalog);

/* Releases a catalog, stops its watcher and joins the watcher thread. NULL is a no-op. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_catalog_destroy(nopeview_catalog_t catalog);

/*
 * Points the catalog at a directory and scans it before returning, so the shell
 * can paint the list immediately. The previous entries are replaced.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_catalog_set_directory(nopeview_catalog_t catalog,
                                                                            const wchar_t* path);

/* Copies the current directory into a caller buffer. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_catalog_get_directory(nopeview_catalog_t catalog,
                                                                            wchar_t* buffer,
                                                                            size_t capacity,
                                                                            size_t* out_length);

/*
 * Applies scan options and rescans. Passing a structure whose struct_size is
 * smaller than sizeof(nopeview_catalog_options_t) is rejected.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_catalog_set_options(nopeview_catalog_t catalog,
                                                                          const nopeview_catalog_options_t* options);

/* Rescans the current directory with the options already in force. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_catalog_refresh(nopeview_catalog_t catalog);

/* Reports how many entries the last scan produced. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_catalog_get_entry_count(nopeview_catalog_t catalog,
                                                                              uint32_t* out_count);

/* Copies the metadata of one entry; index is zero based. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_catalog_get_entry(nopeview_catalog_t catalog,
                                                                        uint32_t index,
                                                                        nopeview_catalog_entry_t* out_entry);

/* Copies the display name of one entry into a caller buffer. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_catalog_get_entry_name(
    nopeview_catalog_t catalog, uint32_t index, wchar_t* buffer, size_t capacity, size_t* out_length);

/* Copies the path to open for one entry into a caller buffer. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_catalog_get_entry_path(
    nopeview_catalog_t catalog, uint32_t index, wchar_t* buffer, size_t capacity, size_t* out_length);

/* Reports the stable thumbnail id of one entry; the id feeds the thumbnail getter. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_catalog_get_thumbnail_id(nopeview_catalog_t catalog,
                                                                               uint32_t index,
                                                                               uint64_t* out_id);

/*
 * Starts ReadDirectoryChangesW on the current directory and posts one
 * NOPEVIEW_EVENT_CATALOG_CHANGED per batch of changes (#0046). Calling it again
 * replaces the previous watch. The queue is kept alive by the watcher.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_catalog_start_watch(nopeview_catalog_t catalog,
                                                                          nopeview_event_queue_t queue,
                                                                          uint64_t request_id);

/* Stops the watcher and joins its thread. Safe when no watch is running. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_catalog_stop_watch(nopeview_catalog_t catalog);

/*
 * Queues low priority thumbnail work for every entry that is not cached, posts
 * NOPEVIEW_EVENT_CATALOG_THUMBNAIL_READY once per finished picture and
 * NOPEVIEW_EVENT_CATALOG_THUMBNAIL_FAILED for a file that does not decode, which
 * also marks the entry broken (#0037). max_size == 0 uses thumbnail_size.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_catalog_request_thumbnails(nopeview_catalog_t catalog,
                                                                                 nopeview_task_t pool,
                                                                                 nopeview_event_queue_t queue,
                                                                                 uint64_t request_id,
                                                                                 uint32_t max_size);

/* Borrows a cached thumbnail. The pixels stay valid until the cache evicts it. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_catalog_get_thumbnail(nopeview_catalog_t catalog,
                                                                            uint64_t thumbnail_id,
                                                                            nopeview_image_t* out_image);

/* Marks or clears the broken flag of one entry, used when an open fails (#0037). */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_catalog_set_entry_broken(nopeview_catalog_t catalog,
                                                                               uint32_t index,
                                                                               int32_t broken);

NOPEVIEW_EXTERN_C_END

#endif /* NOPEVIEW_NOPEVIEW_CATALOG_H */
