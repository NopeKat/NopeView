#ifndef NOPEVIEW_UI_RENDERER_H
#define NOPEVIEW_UI_RENDERER_H

/*
 * Direct2D painter for the image surface and the status bar. It owns the device
 * dependent resources and recreates them after a device loss.
 */

#include <windows.h>

#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>

#include "nopeview/nopeview.h"

namespace nopeview::ui
{

    class Renderer
    {
    public:
        bool Initialize(HWND window);

        /* Called on WM_SIZE; the render target is resized, nothing else changes. */
        void Resize(UINT width, UINT height);

        /* Borrows the pixels of the current document; null clears the surface. */
        void SetImage(const nopeview_image_t* image);
        void ClearImage();

        void Draw(const nopeview_view_state_t& view_state, const std::wstring& status, const std::wstring& notice);

    private:
        bool EnsureDeviceResources();
        void DiscardDeviceResources();
        bool EnsureBitmap();

        HWND window_ = nullptr;
        UINT width_ = 1;
        UINT height_ = 1;

        Microsoft::WRL::ComPtr<ID2D1Factory> factory_;
        Microsoft::WRL::ComPtr<IDWriteFactory> write_factory_;
        Microsoft::WRL::ComPtr<IDWriteTextFormat> text_format_;
        Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> target_;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> background_brush_;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> bar_brush_;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> text_brush_;
        Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap_;

        const void* source_ = nullptr;
        std::uint32_t source_width_ = 0;
        std::uint32_t source_height_ = 0;
        std::uint32_t source_stride_ = 0;
    };

} // namespace nopeview::ui

#endif /* NOPEVIEW_UI_RENDERER_H */
