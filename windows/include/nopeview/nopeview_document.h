#ifndef NOPEVIEW_NOPEVIEW_DOCUMENT_H
#define NOPEVIEW_NOPEVIEW_DOCUMENT_H

/*
 * Decoded documents and the per image view state.
 *
 * A document owns the decoded pixels; a view owns zoom and pan for that
 * document. Every image keeps its own view state, nothing is shared between
 * documents. Pixels stay owned by the kernel: the shell borrows a pointer for
 * as long as the document lives and must never free it.
 */

#include <stdint.h>

#include "nopeview/nopeview.h"
#include "nopeview/nopeview_export.h"
#include "nopeview/nopeview_result.h"

NOPEVIEW_EXTERN_C_BEGIN

#pragma pack(push, 8)

/* Formats the built in WIC path decodes. Order is part of the ABI. */
typedef enum nopeview_image_format
{
    NOPEVIEW_FORMAT_UNKNOWN = 0,
    NOPEVIEW_FORMAT_BMP = 1,
    NOPEVIEW_FORMAT_PNG = 2,
    NOPEVIEW_FORMAT_JPEG = 3,
    NOPEVIEW_FORMAT_GIF = 4,
    NOPEVIEW_FORMAT_TIFF = 5,
    NOPEVIEW_FORMAT_ICO = 6
} nopeview_image_format_t;

/* Pixel layouts handed to the shell. Only premultiplied BGRA exists in P1. */
typedef enum nopeview_pixel_format
{
    NOPEVIEW_PIXEL_FORMAT_UNKNOWN = 0,
    NOPEVIEW_PIXEL_FORMAT_BGRA8_PREMULTIPLIED = 1
} nopeview_pixel_format_t;

/* What the status bar shows: geometry, container and file size. */
typedef struct nopeview_document_info
{
    uint32_t struct_size;
    uint32_t struct_version;
    uint32_t width;
    uint32_t height;
    int32_t format;      /* nopeview_image_format_t */
    int32_t orientation; /* EXIF orientation that was applied, 1 when none. */
    uint64_t file_size;
    uint32_t reserved0;
    uint32_t reserved1;
} nopeview_document_info_t;

#define NOPEVIEW_DOCUMENT_INFO_STRUCT_VERSION 1u

/* Borrowed view of the decoded pixels; valid until the document is closed. */
typedef struct nopeview_image
{
    uint32_t struct_size;
    uint32_t struct_version;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    int32_t pixel_format; /* nopeview_pixel_format_t */
    uint32_t reserved0;
    const void* pixels;
    uint64_t byte_size;
} nopeview_image_t;

#define NOPEVIEW_IMAGE_STRUCT_VERSION 1u

typedef enum nopeview_zoom_mode
{
    NOPEVIEW_ZOOM_FIT = 0,    /* Fit inside the viewport, no upscaling beyond it. */
    NOPEVIEW_ZOOM_ACTUAL = 1, /* One image pixel per device pixel. */
    NOPEVIEW_ZOOM_CUSTOM = 2  /* Anything the user dialled in. */
} nopeview_zoom_mode_t;

/* Geometry of one view. Zoom is a factor: 1.0 is 100%, 0.01 is 1%, 64.0 is 6400%. */
typedef struct nopeview_view_state
{
    uint32_t struct_size;
    uint32_t struct_version;
    int32_t mode;
    uint32_t reserved0;
    double zoom;
    double offset_x; /* Client position of the top left image pixel. */
    double offset_y;
    double viewport_width;
    double viewport_height;
    uint32_t image_width;
    uint32_t image_height;
    uint32_t reserved1;
    int32_t rotation; /* Clockwise quarter turns, 0-3 (#0106). */
    uint32_t reserved2;
} nopeview_view_state_t;

#define NOPEVIEW_VIEW_STATE_STRUCT_VERSION 2u

/* Smallest and largest zoom, fixed by decision #0097. */
#define NOPEVIEW_MIN_ZOOM 0.01
#define NOPEVIEW_MAX_ZOOM 64.0

#pragma pack(pop)

/*
 * Decodes a file on the calling thread. The extension whitelist is tried first,
 * an unknown extension is sniffed from the file header. The caller owns the
 * returned document and must close it.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_document_open(nopeview_runtime_t runtime,
                                                                    const wchar_t* path,
                                                                    nopeview_document_t* out_document);

/*
 * Queues a decode on the pool. Nothing is decoded on the calling thread and no
 * callback fires: when the work ends the queue receives DOCUMENT_READY with the
 * document handle, or DOCUMENT_FAILED with the reason. request_id is echoed back
 * so the shell can drop answers to images it no longer shows.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_document_open_async(nopeview_task_t pool,
                                                                          const wchar_t* path,
                                                                          int32_t priority,
                                                                          nopeview_cancel_token_t token,
                                                                          nopeview_event_queue_t queue,
                                                                          uint64_t request_id);

/* Releases a document and its pixels. Passing NULL is a no-op. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_document_close(nopeview_document_t document);

/* Reports geometry, container, applied orientation and file size. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_document_get_info(nopeview_document_t document,
                                                                        nopeview_document_info_t* out_info);

/* Hands out the borrowed pixel buffer. The pointer dies with the document. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_document_get_image(nopeview_document_t document,
                                                                         nopeview_image_t* out_image);

/*
 * Decodes an image that is already in memory, which is how a pasted clipboard
 * picture is viewed (#0107). The buffer must stay valid for the duration of the
 * call; nothing is kept. Pasted documents never enter the catalog or any cache.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_document_open_memory(nopeview_runtime_t runtime,
                                                                           const void* data,
                                                                           size_t size,
                                                                           nopeview_document_t* out_document);

/* Writes the first frame as a PNG file, used by Save As for pasted pictures (#0107). */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_document_save_png(nopeview_document_t document,
                                                                        const wchar_t* path);

/* Reports the number of frames; animated GIFs report more than one (#0042). */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_document_get_frame_count(nopeview_document_t document,
                                                                               uint32_t* out_count);

/*
 * Borrows one frame and its display delay. Index 0 is the document image, so a
 * caller that only wants the still picture can stay on nopeview_document_get_image.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_document_get_frame(nopeview_document_t document,
                                                                         uint32_t index,
                                                                         nopeview_image_t* out_image,
                                                                         uint32_t* out_delay_ms);

/*
 * Creates the view of a document. The document must outlive the view; a view
 * never keeps the pixels alive on its own.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_view_create(nopeview_document_t document,
                                                                  nopeview_view_t* out_view);

/*
 * Binds the view to another document without recreating the handle, which keeps
 * one view alive for the whole directory (#0106). The state of the previous
 * image is stored under its id and restored when that id comes back; an unknown
 * id starts fitted. image_id zero means an anonymous image.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_view_set_document(nopeview_view_t view,
                                                                        nopeview_document_t document,
                                                                        uint64_t image_id);

/* Rotates the image by quarter turns clockwise (negative turns anticlockwise). */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_view_rotate(nopeview_view_t view, int32_t quarter_turns);

/* Releases a view. Passing NULL is a no-op. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_view_destroy(nopeview_view_t view);

/* Tells the view the client size it draws into; keeps the current centre. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_view_set_viewport(nopeview_view_t view,
                                                                        double width,
                                                                        double height);

/* Copies the current zoom, pan and mode. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_view_get_state(nopeview_view_t view,
                                                                     nopeview_view_state_t* out_state);

/*
 * Multiplies the zoom by factor around a client point, which is how the wheel
 * behaves: the image pixel under the cursor stays under the cursor.
 */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_view_zoom_at(nopeview_view_t view,
                                                                   double factor,
                                                                   double x,
                                                                   double y);

/* Sets an absolute zoom around the viewport centre and clamps it to 1%-6400%. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_view_set_zoom(nopeview_view_t view, double zoom);

/* Moves the image by a client space delta. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_view_pan(nopeview_view_t view, double delta_x, double delta_y);

/* Scales the image to fit the viewport and centres it. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_view_fit(nopeview_view_t view);

/* Returns to 100% and centres the image. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_view_actual_size(nopeview_view_t view);

/* Double click behaviour: fit when zoomed, 100% when already fitted. */
NOPEVIEW_API nopeview_result_t NOPEVIEW_CALL nopeview_view_toggle_fit_actual(nopeview_view_t view);

NOPEVIEW_EXTERN_C_END

#endif /* NOPEVIEW_NOPEVIEW_DOCUMENT_H */
