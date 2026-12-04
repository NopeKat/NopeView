#include "view.h"

#include <algorithm>
#include <cmath>
#include <new>

/*
 * Zoom and pan. Every operation takes the view lock, keeps the zoom inside the
 * fixed 1%-6400% range and leaves the image centred when the viewport changes.
 */

namespace nopeview::kernel::view_math
{

    double ClampZoom(const double zoom)
    {
        if (!(zoom > 0.0))
        {
            return kMinZoomValue;
        }

        return std::clamp(zoom, kMinZoomValue, kMaxZoomValue);
    }

    void ZoomAt(double* zoom, double* offset_x, double* offset_y, const double factor, const double x, const double y)
    {
        if (zoom == nullptr || offset_x == nullptr || offset_y == nullptr || !(factor > 0.0))
        {
            return;
        }

        const double current = ClampZoom(*zoom);
        const double next = ClampZoom(current * factor);
        const double ratio = next / current;

        /* Solve view = image * zoom + offset for the point under the cursor. */
        *offset_x = x - (x - *offset_x) * ratio;
        *offset_y = y - (y - *offset_y) * ratio;
        *zoom = next;
    }

    void Center(const double zoom,
                double* offset_x,
                double* offset_y,
                const std::uint32_t image_width,
                const std::uint32_t image_height,
                const double viewport_width,
                const double viewport_height)
    {
        if (offset_x == nullptr || offset_y == nullptr)
        {
            return;
        }

        *offset_x = (viewport_width - static_cast<double>(image_width) * zoom) / 2.0;
        *offset_y = (viewport_height - static_cast<double>(image_height) * zoom) / 2.0;
    }

    void Fit(double* zoom,
             double* offset_x,
             double* offset_y,
             const std::uint32_t image_width,
             const std::uint32_t image_height,
             const double viewport_width,
             const double viewport_height)
    {
        if (zoom == nullptr || image_width == 0 || image_height == 0 || viewport_width <= 0.0 || viewport_height <= 0.0)
        {
            return;
        }

        const double horizontal = viewport_width / static_cast<double>(image_width);
        const double vertical = viewport_height / static_cast<double>(image_height);

        /* Never upscale past 100% just because the window is larger than the image. */
        *zoom = ClampZoom(std::min({horizontal, vertical, 1.0}));
        Center(*zoom, offset_x, offset_y, image_width, image_height, viewport_width, viewport_height);
    }

    void ActualSize(double* zoom,
                    double* offset_x,
                    double* offset_y,
                    const std::uint32_t image_width,
                    const std::uint32_t image_height,
                    const double viewport_width,
                    const double viewport_height)
    {
        if (zoom == nullptr)
        {
            return;
        }

        *zoom = 1.0;
        Center(*zoom, offset_x, offset_y, image_width, image_height, viewport_width, viewport_height);
    }

} // namespace nopeview::kernel::view_math

namespace
{

    using nopeview::kernel::view_math::ClampZoom;

    bool IsLiveView(const nopeview_view_t view)
    {
        return view != nullptr && view->magic == nopeview::kernel::kViewMagic;
    }

    nopeview_result_t RejectView(const wchar_t* message)
    {
        nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT, message);
        return NOPEVIEW_ERR_INVALID_ARGUMENT;
    }

    /* Quarter turns swap the axes the layout works on. */
    std::uint32_t EffectiveWidth(const nopeview_view& view)
    {
        return (view.rotation & 1) != 0 ? view.image_height : view.image_width;
    }

    std::uint32_t EffectiveHeight(const nopeview_view& view)
    {
        return (view.rotation & 1) != 0 ? view.image_width : view.image_height;
    }

    /* Re-centres at the current zoom, used when the viewport resizes. */
    void RecenterLocked(nopeview_view& view)
    {
        nopeview::kernel::view_math::Center(view.zoom, &view.offset_x, &view.offset_y, EffectiveWidth(view),
                                            EffectiveHeight(view), view.viewport_width, view.viewport_height);
    }

    void FitLocked(nopeview_view& view)
    {
        nopeview::kernel::view_math::Fit(&view.zoom, &view.offset_x, &view.offset_y, EffectiveWidth(view),
                                         EffectiveHeight(view), view.viewport_width, view.viewport_height);
    }

    void ActualSizeLocked(nopeview_view& view)
    {
        nopeview::kernel::view_math::ActualSize(&view.zoom, &view.offset_x, &view.offset_y, EffectiveWidth(view),
                                                EffectiveHeight(view), view.viewport_width, view.viewport_height);
    }

    nopeview_view::SavedState SnapshotLocked(const nopeview_view& view)
    {
        nopeview_view::SavedState state;
        state.zoom = view.zoom;
        state.offset_x = view.offset_x;
        state.offset_y = view.offset_y;
        state.mode = view.mode;
        state.rotation = view.rotation;
        return state;
    }

    void RestoreLocked(nopeview_view& view, const nopeview_view::SavedState& state)
    {
        view.zoom = state.zoom;
        view.offset_x = state.offset_x;
        view.offset_y = state.offset_y;
        view.mode = state.mode;
        view.rotation = state.rotation;
    }

} // namespace

extern "C"
{
    nopeview_result_t NOPEVIEW_CALL nopeview_view_create(nopeview_document_t document, nopeview_view_t* out_view)
    {
        /* Checked inline: the view module must not drag the document module into tests. */
        if (document == nullptr || document->magic != nopeview::kernel::kDocumentMagic || out_view == nullptr)
        {
            return RejectView(L"nopeview_view_create: invalid document or output");
        }

        *out_view = nullptr;

        auto* view = new (std::nothrow) nopeview_view();
        if (view == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_OUT_OF_MEMORY, L"nopeview_view_create: allocation failed");
            return NOPEVIEW_ERR_OUT_OF_MEMORY;
        }

        view->document = document;
        view->image_width = document->image.width;
        view->image_height = document->image.height;
        view->mode = NOPEVIEW_ZOOM_FIT;

        *out_view = view;
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_view_destroy(nopeview_view_t view)
    {
        if (view == nullptr)
        {
            return NOPEVIEW_OK;
        }

        if (!IsLiveView(view))
        {
            return RejectView(L"nopeview_view_destroy: handle is not a live view");
        }

        view->magic = 0;
        delete view;

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_view_set_viewport(nopeview_view_t view,
                                                               const double width,
                                                               const double height)
    {
        if (!IsLiveView(view) || width < 0.0 || height < 0.0)
        {
            return RejectView(L"nopeview_view_set_viewport: invalid handle or size");
        }

        {
            const std::lock_guard<std::mutex> lock(view->mutex);
            view->viewport_width = width;
            view->viewport_height = height;

            if (view->mode == NOPEVIEW_ZOOM_FIT)
            {
                FitLocked(*view);
            }
            else
            {
                RecenterLocked(*view);
            }
        }

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_view_get_state(nopeview_view_t view, nopeview_view_state_t* out_state)
    {
        if (!IsLiveView(view) || out_state == nullptr || out_state->struct_size < sizeof(nopeview_view_state_t))
        {
            return RejectView(L"nopeview_view_get_state: invalid handle or structure");
        }

        const std::lock_guard<std::mutex> lock(view->mutex);

        out_state->struct_size = sizeof(nopeview_view_state_t);
        out_state->struct_version = NOPEVIEW_VIEW_STATE_STRUCT_VERSION;
        out_state->mode = static_cast<std::int32_t>(view->mode);
        out_state->reserved0 = 0;
        out_state->zoom = view->zoom;
        out_state->offset_x = view->offset_x;
        out_state->offset_y = view->offset_y;
        out_state->viewport_width = view->viewport_width;
        out_state->viewport_height = view->viewport_height;
        out_state->image_width = view->image_width;
        out_state->image_height = view->image_height;
        out_state->reserved1 = 0;
        out_state->rotation = view->rotation;
        out_state->reserved2 = 0;

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_view_zoom_at(nopeview_view_t view,
                                                          const double factor,
                                                          const double x,
                                                          const double y)
    {
        if (!IsLiveView(view) || !(factor > 0.0))
        {
            return RejectView(L"nopeview_view_zoom_at: invalid handle or factor");
        }

        {
            const std::lock_guard<std::mutex> lock(view->mutex);
            nopeview::kernel::view_math::ZoomAt(&view->zoom, &view->offset_x, &view->offset_y, factor, x, y);
            view->mode = NOPEVIEW_ZOOM_CUSTOM;
        }

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_view_set_zoom(nopeview_view_t view, const double zoom)
    {
        if (!IsLiveView(view) || !(zoom > 0.0))
        {
            return RejectView(L"nopeview_view_set_zoom: invalid handle or zoom");
        }

        {
            const std::lock_guard<std::mutex> lock(view->mutex);
            const double clamped = ClampZoom(zoom);
            const double factor = clamped / ClampZoom(view->zoom);
            const double centre_x = view->viewport_width / 2.0;
            const double centre_y = view->viewport_height / 2.0;

            nopeview::kernel::view_math::ZoomAt(&view->zoom, &view->offset_x, &view->offset_y, factor, centre_x,
                                                centre_y);
            view->mode = NOPEVIEW_ZOOM_CUSTOM;
        }

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_view_pan(nopeview_view_t view, const double delta_x, const double delta_y)
    {
        if (!IsLiveView(view))
        {
            return RejectView(L"nopeview_view_pan: handle is not a live view");
        }

        {
            const std::lock_guard<std::mutex> lock(view->mutex);
            view->offset_x += delta_x;
            view->offset_y += delta_y;
        }

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_view_fit(nopeview_view_t view)
    {
        if (!IsLiveView(view))
        {
            return RejectView(L"nopeview_view_fit: handle is not a live view");
        }

        {
            const std::lock_guard<std::mutex> lock(view->mutex);
            FitLocked(*view);
            view->mode = NOPEVIEW_ZOOM_FIT;
        }

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_view_actual_size(nopeview_view_t view)
    {
        if (!IsLiveView(view))
        {
            return RejectView(L"nopeview_view_actual_size: handle is not a live view");
        }

        {
            const std::lock_guard<std::mutex> lock(view->mutex);
            ActualSizeLocked(*view);
            view->mode = NOPEVIEW_ZOOM_ACTUAL;
        }

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_view_toggle_fit_actual(nopeview_view_t view)
    {
        if (!IsLiveView(view))
        {
            return RejectView(L"nopeview_view_toggle_fit_actual: handle is not a live view");
        }

        {
            const std::lock_guard<std::mutex> lock(view->mutex);
            if (view->mode == NOPEVIEW_ZOOM_FIT)
            {
                ActualSizeLocked(*view);
                view->mode = NOPEVIEW_ZOOM_ACTUAL;
            }
            else
            {
                FitLocked(*view);
                view->mode = NOPEVIEW_ZOOM_FIT;
            }
        }

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_view_set_document(nopeview_view_t view,
                                                               nopeview_document_t document,
                                                               const uint64_t image_id)
    {
        if (!IsLiveView(view) || document == nullptr || document->magic != nopeview::kernel::kDocumentMagic)
        {
            return RejectView(L"nopeview_view_set_document: invalid view or document");
        }

        {
            const std::lock_guard<std::mutex> lock(view->mutex);

            if (view->document != nullptr && view->image_id != 0)
            {
                view->saved[view->image_id] = SnapshotLocked(*view);
            }

            view->document = document;
            view->image_id = image_id;
            view->image_width = document->image.width;
            view->image_height = document->image.height;

            const auto stored = image_id != 0 ? view->saved.find(image_id) : view->saved.end();
            if (stored != view->saved.end())
            {
                RestoreLocked(*view, stored->second);
                if (view->mode == NOPEVIEW_ZOOM_FIT)
                {
                    FitLocked(*view);
                }
            }
            else
            {
                view->zoom = 1.0;
                view->rotation = 0;
                view->mode = NOPEVIEW_ZOOM_FIT;
                FitLocked(*view);
            }
        }

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_view_rotate(nopeview_view_t view, const int32_t quarter_turns)
    {
        if (!IsLiveView(view))
        {
            return RejectView(L"nopeview_view_rotate: handle is not a live view");
        }

        {
            const std::lock_guard<std::mutex> lock(view->mutex);
            const std::int32_t normalized = ((view->rotation + quarter_turns) % 4 + 4) % 4;
            view->rotation = normalized;

            if (view->mode == NOPEVIEW_ZOOM_FIT)
            {
                FitLocked(*view);
            }
            else
            {
                RecenterLocked(*view);
            }
        }

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }
} // extern "C"
