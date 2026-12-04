#ifndef NOPEVIEW_KERNEL_VIEW_H
#define NOPEVIEW_KERNEL_VIEW_H

/*
 * View handle and the pure zoom/pan math behind it. The math lives in its own
 * namespace so tests can exercise it without a document.
 */

#include <cstdint>
#include <mutex>

#include "document.h"
#include "kernel_internal.h"

namespace nopeview::kernel::view_math
{

    inline constexpr double kMinZoomValue = NOPEVIEW_MIN_ZOOM;
    inline constexpr double kMaxZoomValue = NOPEVIEW_MAX_ZOOM;

    double ClampZoom(double zoom);

    /* Multiplies zoom by factor around a client point; the point under x,y stays put. */
    void ZoomAt(double* zoom, double* offset_x, double* offset_y, double factor, double x, double y);

    /* Scales the image to fit and centres it; leaves the state alone without a viewport. */
    void Fit(double* zoom,
             double* offset_x,
             double* offset_y,
             std::uint32_t image_width,
             std::uint32_t image_height,
             double viewport_width,
             double viewport_height);

    /* Uses 100% and centres the image. */
    void ActualSize(double* zoom,
                    double* offset_x,
                    double* offset_y,
                    std::uint32_t image_width,
                    std::uint32_t image_height,
                    double viewport_width,
                    double viewport_height);

    /* Keeps the image centred at the current zoom, used when the viewport changes. */
    void Center(double zoom,
                double* offset_x,
                double* offset_y,
                std::uint32_t image_width,
                std::uint32_t image_height,
                double viewport_width,
                double viewport_height);

} // namespace nopeview::kernel::view_math

struct nopeview_view
{
    nopeview_view() = default;

    std::uint32_t magic = nopeview::kernel::kViewMagic;
    mutable std::mutex mutex;
    nopeview_document_t document = nullptr;
    double zoom = 1.0;
    double offset_x = 0.0;
    double offset_y = 0.0;
    double viewport_width = 0.0;
    double viewport_height = 0.0;
    std::uint32_t image_width = 0;
    std::uint32_t image_height = 0;
    nopeview_zoom_mode_t mode = NOPEVIEW_ZOOM_FIT;
};

#endif /* NOPEVIEW_KERNEL_VIEW_H */
