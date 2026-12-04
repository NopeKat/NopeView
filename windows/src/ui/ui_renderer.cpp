#include "ui_renderer.h"

#include <algorithm>
#include <cmath>

/*
 * Direct2D and DirectWrite drawing. Only the command bar, the list, the image
 * area and the status bar are painted here; the window frame stays opaque, so
 * Mica and Acrylic stay out.
 */

namespace nopeview::ui
{
    namespace
    {

        constexpr float kCommandFontSize = 12.0f;
        constexpr float kListFontSize = 13.0f;
        constexpr float kStatusFontSize = 12.0f;
        constexpr float kStatusPadding = 10.0f;
        constexpr float kListTextLeft = 62.0f;

        const D2D1_COLOR_F kBackgroundColor = D2D1::ColorF(0.09f, 0.09f, 0.10f);
        const D2D1_COLOR_F kBarColor = D2D1::ColorF(0.15f, 0.15f, 0.16f);
        const D2D1_COLOR_F kListColor = D2D1::ColorF(0.12f, 0.12f, 0.13f);
        const D2D1_COLOR_F kSelectionColor = D2D1::ColorF(0.22f, 0.22f, 0.25f);
        const D2D1_COLOR_F kAccentColor = D2D1::ColorF(0.20f, 0.45f, 0.85f);
        const D2D1_COLOR_F kTextColor = D2D1::ColorF(0.88f, 0.88f, 0.90f);
        const D2D1_COLOR_F kMutedColor = D2D1::ColorF(0.52f, 0.52f, 0.55f);

        HRESULT CreateFormat(IDWriteFactory* factory,
                             const float size,
                             const DWRITE_TEXT_ALIGNMENT alignment,
                             IDWriteTextFormat** out_format)
        {
            HRESULT result =
                factory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                          DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", out_format);
            if (FAILED(result))
            {
                return result;
            }

            (*out_format)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            (*out_format)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            (*out_format)->SetTextAlignment(alignment);
            return S_OK;
        }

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

        if (FAILED(CreateFormat(write_factory_.Get(), kStatusFontSize, DWRITE_TEXT_ALIGNMENT_LEADING,
                                status_format_.ReleaseAndGetAddressOf())) ||
            FAILED(CreateFormat(write_factory_.Get(), kListFontSize, DWRITE_TEXT_ALIGNMENT_LEADING,
                                list_format_.ReleaseAndGetAddressOf())) ||
            FAILED(CreateFormat(write_factory_.Get(), kCommandFontSize, DWRITE_TEXT_ALIGNMENT_CENTER,
                                button_format_.ReleaseAndGetAddressOf())))
        {
            return false;
        }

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
            FAILED(target_->CreateSolidColorBrush(kListColor, list_brush_.ReleaseAndGetAddressOf())) ||
            FAILED(target_->CreateSolidColorBrush(kSelectionColor, selection_brush_.ReleaseAndGetAddressOf())) ||
            FAILED(target_->CreateSolidColorBrush(kAccentColor, accent_brush_.ReleaseAndGetAddressOf())) ||
            FAILED(target_->CreateSolidColorBrush(kTextColor, text_brush_.ReleaseAndGetAddressOf())) ||
            FAILED(target_->CreateSolidColorBrush(kMutedColor, muted_brush_.ReleaseAndGetAddressOf())))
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

    ID2D1Bitmap* Renderer::EnsureThumbnail(const ListRow& row)
    {
        if (row.thumbnail == nullptr || row.thumbnail_width == 0 || row.thumbnail_height == 0 || target_ == nullptr)
        {
            return nullptr;
        }

        const auto existing = thumbnails_.find(row.thumbnail_id);
        if (existing != thumbnails_.end() && existing->second != nullptr)
        {
            return existing->second.Get();
        }

        const D2D1_BITMAP_PROPERTIES properties =
            D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap;
        const HRESULT result =
            target_->CreateBitmap(D2D1::SizeU(row.thumbnail_width, row.thumbnail_height), row.thumbnail,
                                  row.thumbnail_stride, properties, bitmap.GetAddressOf());
        if (FAILED(result))
        {
            return nullptr;
        }

        thumbnails_[row.thumbnail_id] = bitmap;
        return bitmap.Get();
    }

    void Renderer::DiscardDeviceResources()
    {
        thumbnails_.clear();
        bitmap_.Reset();
        background_brush_.Reset();
        bar_brush_.Reset();
        list_brush_.Reset();
        selection_brush_.Reset();
        accent_brush_.Reset();
        text_brush_.Reset();
        muted_brush_.Reset();
        target_.Reset();
    }

    void Renderer::Draw(const Frame& frame)
    {
        if (!EnsureDeviceResources())
        {
            return;
        }

        target_->BeginDraw();
        target_->SetTransform(D2D1::Matrix3x2F::Identity());
        target_->Clear(kBackgroundColor);

        const float width = static_cast<float>(width_);
        const float height = static_cast<float>(height_);
        const float status_top = std::max(kCommandBarHeight, height - kStatusBarHeight);
        const float list_right = std::min(kListWidth, width);
        const float image_left = list_right + 1.0f;

        /* Command bar. */
        target_->FillRectangle(D2D1::RectF(0.0f, 0.0f, width, kCommandBarHeight), bar_brush_.Get());
        for (std::size_t index = 0; index < frame.commands.size(); ++index)
        {
            const D2D1_RECT_F rect = CommandButtonRect(index, frame.commands.size(), width);
            if (rect.right <= 0.0f || rect.left >= width)
            {
                continue;
            }

            if (frame.commands[index].active)
            {
                target_->FillRectangle(rect, accent_brush_.Get());
            }

            const std::wstring& label = frame.commands[index].label;
            target_->DrawTextW(label.c_str(), static_cast<UINT32>(label.size()), button_format_.Get(), rect,
                               text_brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }

        /* File list. */
        target_->FillRectangle(D2D1::RectF(0.0f, kCommandBarHeight, list_right, status_top), list_brush_.Get());
        target_->PushAxisAlignedClip(D2D1::RectF(0.0f, kCommandBarHeight, list_right, status_top),
                                     D2D1_ANTIALIAS_MODE_ALIASED);

        for (std::size_t index = 0; index < frame.rows.size(); ++index)
        {
            const ListRow& row = frame.rows[index];
            const float top = kCommandBarHeight + frame.list_offset + static_cast<float>(index) * kRowHeight;
            const float bottom = top + kRowHeight;
            if (bottom <= kCommandBarHeight || top >= status_top)
            {
                continue;
            }

            const D2D1_RECT_F row_rect = D2D1::RectF(0.0f, top, list_right, bottom);
            if (row.selected)
            {
                target_->FillRectangle(row_rect, selection_brush_.Get());
            }

            const float box_left = kListPadding;
            const float box_top = top + (kRowHeight - kThumbnailBox) / 2.0f;
            const D2D1_RECT_F box = D2D1::RectF(box_left, box_top, box_left + kThumbnailBox, box_top + kThumbnailBox);
            target_->FillRectangle(box, bar_brush_.Get());

            if (ID2D1Bitmap* thumbnail = EnsureThumbnail(row))
            {
                const float scale = std::min({kThumbnailBox / static_cast<float>(row.thumbnail_width),
                                              kThumbnailBox / static_cast<float>(row.thumbnail_height), 1.0f});
                const float drawn_width = static_cast<float>(row.thumbnail_width) * scale;
                const float drawn_height = static_cast<float>(row.thumbnail_height) * scale;
                const D2D1_RECT_F destination = D2D1::RectF(
                    box_left + (kThumbnailBox - drawn_width) / 2.0f, box_top + (kThumbnailBox - drawn_height) / 2.0f,
                    box_left + (kThumbnailBox + drawn_width) / 2.0f, box_top + (kThumbnailBox + drawn_height) / 2.0f);
                target_->DrawBitmap(thumbnail, &destination, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, nullptr);
            }

            const D2D1_RECT_F text_rect = D2D1::RectF(
                kListTextLeft, top + 2.0f, std::max(kListTextLeft, list_right - kListPadding), bottom - 2.0f);
            target_->DrawTextW(row.name.c_str(), static_cast<UINT32>(row.name.size()), list_format_.Get(), text_rect,
                               row.broken ? muted_brush_.Get() : text_brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }

        target_->PopAxisAlignedClip();

        /* Divider and image area. */
        if (list_right < width)
        {
            target_->FillRectangle(D2D1::RectF(list_right, kCommandBarHeight, image_left, status_top),
                                   bar_brush_.Get());
        }

        target_->PushAxisAlignedClip(D2D1::RectF(image_left, kCommandBarHeight, width, status_top),
                                     D2D1_ANTIALIAS_MODE_ALIASED);

        const bool has_picture = EnsureBitmap() && frame.view_state.zoom > 0.0;
        if (has_picture)
        {
            const int32_t rotation = frame.view_state.rotation & 3;
            const bool swap_axes = (rotation & 1) != 0;
            const double effective_width =
                swap_axes ? static_cast<double>(source_height_) : static_cast<double>(source_width_);
            const double effective_height =
                swap_axes ? static_cast<double>(source_width_) : static_cast<double>(source_height_);
            const float scale = static_cast<float>(frame.view_state.zoom);

            const float center_x = image_left + static_cast<float>(frame.view_state.offset_x) +
                                   static_cast<float>(effective_width * frame.view_state.zoom) / 2.0f;
            const float center_y = kCommandBarHeight + static_cast<float>(frame.view_state.offset_y) +
                                   static_cast<float>(effective_height * frame.view_state.zoom) / 2.0f;

            const float half_width = static_cast<float>(source_width_) * scale / 2.0f;
            const float half_height = static_cast<float>(source_height_) * scale / 2.0f;
            const D2D1_RECT_F destination = D2D1::RectF(center_x - half_width, center_y - half_height,
                                                        center_x + half_width, center_y + half_height);

            /* Above 100% show real pixels, below it let the GPU filter. */
            const D2D1_BITMAP_INTERPOLATION_MODE interpolation =
                scale >= 2.0f ? D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_BITMAP_INTERPOLATION_MODE_LINEAR;

            if (rotation != 0)
            {
                target_->SetTransform(D2D1::Matrix3x2F::Rotation(static_cast<float>(rotation) * 90.0f,
                                                                 D2D1::Point2F(center_x, center_y)));
            }

            target_->DrawBitmap(bitmap_.Get(), &destination, 1.0f, interpolation, nullptr);
            target_->SetTransform(D2D1::Matrix3x2F::Identity());
        }
        else if (!frame.notice.empty())
        {
            const D2D1_RECT_F area =
                D2D1::RectF(image_left + 16.0f, kCommandBarHeight + 12.0f, width - 16.0f, status_top - 12.0f);
            target_->DrawTextW(frame.notice.c_str(), static_cast<UINT32>(frame.notice.size()), list_format_.Get(), area,
                               text_brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }

        target_->PopAxisAlignedClip();

        /* Status bar. */
        if (status_top < height)
        {
            target_->FillRectangle(D2D1::RectF(0.0f, status_top, width, height), bar_brush_.Get());

            if (!frame.status.empty())
            {
                const D2D1_RECT_F text_area = D2D1::RectF(kStatusPadding, status_top, width - kStatusPadding, height);
                target_->DrawTextW(frame.status.c_str(), static_cast<UINT32>(frame.status.size()), status_format_.Get(),
                                   text_area, text_brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
            }
        }

        const HRESULT result = target_->EndDraw();
        if (result == D2DERR_RECREATE_TARGET)
        {
            DiscardDeviceResources();
        }
    }

} // namespace nopeview::ui
