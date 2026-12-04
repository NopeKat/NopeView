#include "ui_renderer.h"

#include <algorithm>

/*
 * Direct2D and DirectWrite drawing. Only the image area and the status bar are
 * painted here; the window frame stays opaque, so Mica and Acrylic stay out.
 */

namespace nopeview::ui
{
    namespace
    {

        constexpr float kStatusBarHeight = 26.0f;
        constexpr float kStatusPadding = 10.0f;
        constexpr float kStatusFontSize = 12.0f;

        const D2D1_COLOR_F kBackgroundColor = D2D1::ColorF(0.09f, 0.09f, 0.10f);
        const D2D1_COLOR_F kBarColor = D2D1::ColorF(0.15f, 0.15f, 0.16f);
        const D2D1_COLOR_F kTextColor = D2D1::ColorF(0.88f, 0.88f, 0.90f);

    } // namespace

    bool Renderer::Initialize(const HWND window)
    {
        window_ = window;

        HRESULT result = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf());
        if (FAILED(result))
        {
            return false;
        }

        result = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                     reinterpret_cast<IUnknown**>(write_factory_.ReleaseAndGetAddressOf()));
        if (FAILED(result))
        {
            return false;
        }

        result = write_factory_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                                  DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, kStatusFontSize,
                                                  L"en-us", text_format_.ReleaseAndGetAddressOf());
        if (FAILED(result))
        {
            return false;
        }

        text_format_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        text_format_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        return true;
    }

    void Renderer::Resize(const UINT width, const UINT height)
    {
        width_ = std::max(1u, width);
        height_ = std::max(1u, height);

        if (target_ != nullptr)
        {
            target_->Resize(D2D1::SizeU(width_, height_));
        }
    }

    void Renderer::SetImage(const nopeview_image_t* image)
    {
        bitmap_.Reset();

        if (image == nullptr || image->pixels == nullptr)
        {
            ClearImage();
            return;
        }

        source_ = image->pixels;
        source_width_ = image->width;
        source_height_ = image->height;
        source_stride_ = image->stride;
    }

    void Renderer::ClearImage()
    {
        bitmap_.Reset();
        source_ = nullptr;
        source_width_ = 0;
        source_height_ = 0;
        source_stride_ = 0;
    }

    bool Renderer::EnsureDeviceResources()
    {
        if (target_ != nullptr)
        {
            return true;
        }

        if (factory_ == nullptr || window_ == nullptr)
        {
            return false;
        }

        const D2D1_SIZE_U size = D2D1::SizeU(width_, height_);
        const HRESULT result = factory_->CreateHwndRenderTarget(
            D2D1::RenderTargetProperties(), D2D1::HwndRenderTargetProperties(window_, size, D2D1_PRESENT_OPTIONS_NONE),
            target_.ReleaseAndGetAddressOf());
        if (FAILED(result))
        {
            return false;
        }

        if (FAILED(target_->CreateSolidColorBrush(kBackgroundColor, background_brush_.ReleaseAndGetAddressOf())) ||
            FAILED(target_->CreateSolidColorBrush(kBarColor, bar_brush_.ReleaseAndGetAddressOf())) ||
            FAILED(target_->CreateSolidColorBrush(kTextColor, text_brush_.ReleaseAndGetAddressOf())))
        {
            return false;
        }

        return true;
    }

    bool Renderer::EnsureBitmap()
    {
        if (bitmap_ != nullptr)
        {
            return true;
        }

        if (source_ == nullptr || target_ == nullptr || source_width_ == 0 || source_height_ == 0)
        {
            return false;
        }

        const D2D1_BITMAP_PROPERTIES properties =
            D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        const HRESULT result = target_->CreateBitmap(D2D1::SizeU(source_width_, source_height_), source_,
                                                     source_stride_, properties, bitmap_.ReleaseAndGetAddressOf());
        return SUCCEEDED(result);
    }

    void Renderer::DiscardDeviceResources()
    {
        bitmap_.Reset();
        background_brush_.Reset();
        bar_brush_.Reset();
        text_brush_.Reset();
        target_.Reset();
    }

    void Renderer::Draw(const nopeview_view_state_t& view_state, const std::wstring& status, const std::wstring& notice)
    {
        if (!EnsureDeviceResources())
        {
            return;
        }

        target_->BeginDraw();
        target_->SetTransform(D2D1::Matrix3x2F::Identity());
        target_->Clear(kBackgroundColor);

        const float bar_top = static_cast<float>(height_) - kStatusBarHeight;

        if (EnsureBitmap() && view_state.zoom > 0.0)
        {
            const float scale = static_cast<float>(view_state.zoom);
            const D2D1_RECT_F destination =
                D2D1::RectF(static_cast<float>(view_state.offset_x), static_cast<float>(view_state.offset_y),
                            static_cast<float>(view_state.offset_x) + static_cast<float>(source_width_) * scale,
                            static_cast<float>(view_state.offset_y) + static_cast<float>(source_height_) * scale);

            /* Above 100% show real pixels, below it let the GPU filter. */
            const D2D1_BITMAP_INTERPOLATION_MODE interpolation =
                scale >= 2.0f ? D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_BITMAP_INTERPOLATION_MODE_LINEAR;

            target_->DrawBitmap(bitmap_.Get(), &destination, 1.0f, interpolation, nullptr);
        }
        else if (!notice.empty())
        {
            const D2D1_RECT_F area = D2D1::RectF(0.0f, 0.0f, static_cast<float>(width_), std::max(0.0f, bar_top));
            target_->DrawTextW(notice.c_str(), static_cast<UINT32>(notice.size()), text_format_.Get(), area,
                               text_brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }

        if (bar_top > 0.0f)
        {
            const D2D1_RECT_F bar = D2D1::RectF(0.0f, bar_top, static_cast<float>(width_), static_cast<float>(height_));
            target_->FillRectangle(bar, bar_brush_.Get());

            if (!status.empty())
            {
                const D2D1_RECT_F text_area = D2D1::RectF(
                    kStatusPadding, bar_top, static_cast<float>(width_) - kStatusPadding, static_cast<float>(height_));
                target_->DrawTextW(status.c_str(), static_cast<UINT32>(status.size()), text_format_.Get(), text_area,
                                   text_brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
            }
        }

        const HRESULT result = target_->EndDraw();
        if (result == D2DERR_RECREATE_TARGET)
        {
            DiscardDeviceResources();
        }
    }

} // namespace nopeview::ui
