#ifndef NOPEVIEW_UI_RENDERER_H
#define NOPEVIEW_UI_RENDERER_H

/*
 * Direct2D painter for the command bar, the file list, the image surface and the
 * status bar. It owns the device dependent resources and recreates them after a
 * device loss. The shell builds one immutable frame description per paint.
 */

#include <windows.h>

#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "nopeview/nopeview.h"

namespace nopeview::ui
{

    inline constexpr float kCommandBarHeight = 34.0f;
    inline constexpr float kStatusBarHeight = 26.0f;
    inline constexpr float kListWidth = 260.0f;
    inline constexpr float kRowHeight = 56.0f;
    inline constexpr float kThumbnailBox = 44.0f;
    inline constexpr float kListPadding = 8.0f;
    inline constexpr float kCommandLeft = 8.0f;
    inline constexpr float kCommandTop = 4.0f;
    inline constexpr float kCommandHeight = 26.0f;
    inline constexpr float kCommandGap = 6.0f;

    /* Shared by the painter and the hit test, so a click always lands on its label. */
    inline float CommandButtonWidth(const std::size_t count, const float width)
    {
        if (count == 0)
        {
            return 0.0f;
        }

        const float available = width - 2.0f * kCommandLeft - kCommandGap * static_cast<float>(count - 1);
        return available / static_cast<float>(count);
    }

    inline D2D1_RECT_F CommandButtonRect(const std::size_t index, const std::size_t count, const float width)
    {
        const float button_width = CommandButtonWidth(count, width);
        const float left = kCommandLeft + static_cast<float>(index) * (button_width + kCommandGap);
        return D2D1::RectF(left, kCommandTop, left + button_width, kCommandTop + kCommandHeight);
    }

    struct ListRow
    {
        std::wstring name;
        bool selected = false;
        bool broken = false;
        const void* thumbnail = nullptr;
        std::uint32_t thumbnail_width = 0;
        std::uint32_t thumbnail_height = 0;
        std::uint32_t thumbnail_stride = 0;
        std::uint64_t thumbnail_id = 0;
    };

    struct CommandButton
    {
        std::wstring label;
        bool active = false;
    };

    struct Frame
    {
        nopeview_view_state_t view_state{};
        std::wstring status;
        std::wstring notice;
        std::vector<CommandButton> commands;
        std::vector<ListRow> rows;
        float list_offset = 0.0f;
    };

    class Renderer
    {
    public:
        bool Initialize(HWND window);

        /* Called on WM_SIZE; the render target is resized, nothing else changes. */
        void Resize(UINT width, UINT height);

        /* Borrows the pixels of the current document; null clears the surface. */
        void SetImage(const nopeview_image_t* image);
        void ClearImage();

        void Draw(const Frame& frame);

    private:
        bool EnsureDeviceResources();
        void DiscardDeviceResources();
        bool EnsureBitmap();
        ID2D1Bitmap* EnsureThumbnail(const ListRow& row);

        HWND window_ = nullptr;
        UINT width_ = 1;
        UINT height_ = 1;

        Microsoft::WRL::ComPtr<ID2D1Factory> factory_;
        Microsoft::WRL::ComPtr<IDWriteFactory> write_factory_;
        Microsoft::WRL::ComPtr<IDWriteTextFormat> status_format_;
        Microsoft::WRL::ComPtr<IDWriteTextFormat> list_format_;
        Microsoft::WRL::ComPtr<IDWriteTextFormat> button_format_;
        Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> target_;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> background_brush_;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> bar_brush_;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> list_brush_;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> selection_brush_;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> accent_brush_;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> text_brush_;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> muted_brush_;
        Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap_;
        std::unordered_map<std::uint64_t, Microsoft::WRL::ComPtr<ID2D1Bitmap>> thumbnails_;

        const void* source_ = nullptr;
        std::uint32_t source_width_ = 0;
        std::uint32_t source_height_ = 0;
        std::uint32_t source_stride_ = 0;
    };

} // namespace nopeview::ui

#endif /* NOPEVIEW_UI_RENDERER_H */
