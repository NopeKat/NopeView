#ifndef NOPEVIEW_NOPEVIEW_H
#define NOPEVIEW_NOPEVIEW_H

/*
 * NopeView public C ABI, version 0.
 *
 * Rules that hold for the whole surface:
 *   - Opaque handles only, each with an explicit destroy call.
 *   - No C++ or STL types cross the boundary.
 *   - Outputs are written through pointers; the return value is always a status code.
 *   - Strings are UTF-16 (const wchar_t*); the caller owns every buffer.
 *   - Every function is thread safe and may be called from any thread.
 *   - Asynchronous work is reported by polling, never by callbacks.
 *   - Every structure starts with struct_size and struct_version so it can grow.
 */

#include <stddef.h>
#include <stdint.h>

#include "nopeview/nopeview_export.h"
#include "nopeview/nopeview_result.h"
#include "nopeview/nopeview_version.h"

NOPEVIEW_EXTERN_C_BEGIN

/* Opaque handle families. A handle created by one DLL is only valid for that DLL. */
typedef struct nopeview_runtime* nopeview_runtime_t;
typedef struct nopeview_document* nopeview_document_t;
typedef struct nopeview_view* nopeview_view_t;
typedef struct nopeview_catalog* nopeview_catalog_t;
typedef struct nopeview_task* nopeview_task_t;
typedef struct nopeview_event_queue* nopeview_event_queue_t;
typedef struct nopeview_config* nopeview_config_t;
typedef struct nopeview_plugin* nopeview_plugin_t;
typedef struct nopeview_draw* nopeview_draw_t;
typedef struct nopeview_cancel_token* nopeview_cancel_token_t;

/* All structures crossing the ABI boundary use explicit 8-byte packing. */
#pragma pack(push, 8)

/* Product and ABI version reported by nopeview_get_version(). */
typedef struct nopeview_version_info
{
    uint32_t struct_size;    /* Set by the caller to sizeof(nopeview_version_info_t). */
    uint32_t struct_version; /* Set by the caller to NOPEVIEW_VERSION_INFO_STRUCT_VERSION. */
    uint32_t major;
    uint32_t minor;
    uint32_t patch;
    uint32_t tweak;
    uint32_t abi_version;
    uint32_t reserved0;
} nopeview_version_info_t;

#pragma pack(pop)

/*
 * Creates the kernel runtime. The caller owns the handle and must pass it to
 * nopeview_runtime_destroy(). Creating a second runtime is not supported and
 * returns NOPEVIEW_ERR_INVALID_STATE.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_runtime_create(nopeview_runtime_t* out_runtime);

/* Releases a runtime created by nopeview_runtime_create(). Passing NULL is a no-op. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_runtime_destroy(nopeview_runtime_t runtime);

/*
 * Reports the product and ABI version. The caller must initialize struct_size
 * before the call; a struct_size smaller than sizeof(nopeview_version_info_t)
 * is rejected with NOPEVIEW_ERR_INVALID_ARGUMENT.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_get_version(nopeview_version_info_t* out_version);

/* Reports the coarse interface version, mirrored as NOPEVIEW_ABI_VERSION. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_get_abi_version(uint32_t* out_abi_version);

/*
 * Copies the message of the last failure on the calling thread into buffer as a
 * null terminated UTF-16 string. Returns NOPEVIEW_ERR_BUFFER_TOO_SMALL and leaves
 * buffer empty when capacity cannot hold the message.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_get_error(wchar_t* buffer, size_t capacity);

/* Returns the status code recorded by the last failure on the calling thread. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_get_last_error_code(void);

NOPEVIEW_EXTERN_C_END

/*
 * Module headers. Including nopeview.h alone gives the whole surface; each of
 * them also stands on its own and includes this file first.
 */
#include "nopeview/nopeview_document.h"
#include "nopeview/nopeview_event.h"
#include "nopeview/nopeview_task.h"
#include "nopeview/nopeview_catalog.h"

#endif /* NOPEVIEW_NOPEVIEW_H */
