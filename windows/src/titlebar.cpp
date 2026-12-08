// ③-2：自绘标题栏实现。图标/按钮全部用 D2D path geometry 矢量绘制，
// 程序名用 DirectWrite（Segoe UI Variable，Win10 回退 Segoe UI）。
#include <algorithm>
#include <cstdio>
#include <cwchar>

#include <windows.h>
#include <dwrite.h>
#include <wincodec.h>

#include "dpi.h"
#include "titlebar.h"

namespace NopeView
{
namespace
{
constexpr const wchar_t kProgramName[] = L"NopeView";
// 以下均为 DIP（设备无关像素），由渲染目标的 DPI 统一放大。
constexpr float kIconLeft = 11.0f;
constexpr float kTextGap = 8.0f;
constexpr float kCaptionFontSize = 12.0f;  // Fluent 2 Caption

void AddQuad(ID2D1GeometrySink* sink, float x1, float y1, float x2, float y2,
             float x3, float y3, float x4, float y4)
{
    sink->BeginFigure(D2D1::Point2F(x1, y1), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(x2, y2));
    sink->AddLine(D2D1::Point2F(x3, y3));
    sink->AddLine(D2D1::Point2F(x4, y4));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
}

// 空心矩形：外框顺时针、内框逆时针，配合 ALTERNATE 填充模式形成 2px 边框。
void AddHollowRect(ID2D1GeometrySink* sink, float left, float top, float right, float bottom, float thickness)
{
    sink->BeginFigure(D2D1::Point2F(left, top), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(right, top));
    sink->AddLine(D2D1::Point2F(right, bottom));
    sink->AddLine(D2D1::Point2F(left, bottom));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);

    sink->BeginFigure(D2D1::Point2F(left + thickness, top + thickness), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(left + thickness, bottom - thickness));
    sink->AddLine(D2D1::Point2F(right - thickness, bottom - thickness));
    sink->AddLine(D2D1::Point2F(right - thickness, top + thickness));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
}

ID2D1PathGeometry* CreateMinimizeGeometry(ID2D1Factory* factory)
{
    ID2D1PathGeometry* geometry = nullptr;
    if (FAILED(factory->CreatePathGeometry(&geometry)))
    {
        return nullptr;
    }
    ID2D1GeometrySink* sink = nullptr;
    if (FAILED(geometry->Open(&sink)))
    {
        geometry->Release();
        return nullptr;
    }
    // 一条横条：x 4~12，y 10~11。
    AddQuad(sink, 4.0f, 10.0f, 12.0f, 10.0f, 12.0f, 11.0f, 4.0f, 11.0f);
    (void)sink->Close();
    sink->Release();
    return geometry;
}

ID2D1PathGeometry* CreateMaximizeGeometry(ID2D1Factory* factory)
{
    ID2D1PathGeometry* geometry = nullptr;
    if (FAILED(factory->CreatePathGeometry(&geometry)))
    {
        return nullptr;
    }
    ID2D1GeometrySink* sink = nullptr;
    if (FAILED(geometry->Open(&sink)))
    {
        geometry->Release();
        return nullptr;
    }
    sink->SetFillMode(D2D1_FILL_MODE_ALTERNATE);
    AddHollowRect(sink, 3.0f, 3.0f, 13.0f, 13.0f, 1.5f);
    (void)sink->Close();
    sink->Release();
    return geometry;
}

ID2D1PathGeometry* CreateRestoreGeometry(ID2D1Factory* factory)
{
    ID2D1PathGeometry* geometry = nullptr;
    if (FAILED(factory->CreatePathGeometry(&geometry)))
    {
        return nullptr;
    }
    ID2D1GeometrySink* sink = nullptr;
    if (FAILED(geometry->Open(&sink)))
    {
        geometry->Release();
        return nullptr;
    }
    sink->SetFillMode(D2D1_FILL_MODE_ALTERNATE);
    // 后面大框 + 前面小框，形成经典的还原/向下还原图标。
    AddHollowRect(sink, 5.0f, 5.0f, 14.0f, 14.0f, 1.5f);
    AddHollowRect(sink, 2.0f, 2.0f, 11.0f, 11.0f, 1.5f);
    (void)sink->Close();
    sink->Release();
    return geometry;
}

ID2D1PathGeometry* CreateCloseGeometry(ID2D1Factory* factory)
{
    ID2D1PathGeometry* geometry = nullptr;
    if (FAILED(factory->CreatePathGeometry(&geometry)))
    {
        return nullptr;
    }
    ID2D1GeometrySink* sink = nullptr;
    if (FAILED(geometry->Open(&sink)))
    {
        geometry->Release();
        return nullptr;
    }
    // 两条斜的粗线组成 X，1.5px 半宽。
    AddQuad(sink, 3.5f, 4.6f, 4.6f, 3.5f, 12.5f, 11.4f, 11.4f, 12.5f);
    AddQuad(sink, 11.4f, 3.5f, 12.5f, 4.6f, 4.6f, 12.5f, 3.5f, 11.4f);
    (void)sink->Close();
    sink->Release();
    return geometry;
}

// 从 ico 资源取图标，转成 D2D 位图。WIC 走已初始化的 COM。
// ③-4：目标像素 = 16 DIP × 缩放（20/24/28/32…）。ico 里已备好对应条目，
// LoadImage 会挑"不小于请求尺寸的最小条目"，100%～200% 都拿到原生像素、无需放大。
ID2D1Bitmap* LoadIconBitmap(ID2D1RenderTarget* target, HINSTANCE instance, UINT dpi)
{
    const int pixelSize = Dpi::DipsToPixels(TitleBar::kIconSize, dpi);
    HICON icon = static_cast<HICON>(::LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                                 pixelSize, pixelSize, LR_DEFAULTCOLOR));
    if (icon == nullptr)
    {
        return nullptr;
    }

    ID2D1Bitmap* bitmap = nullptr;
    IWICImagingFactory* wicFactory = nullptr;
    if (SUCCEEDED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                     IID_PPV_ARGS(&wicFactory))))
    {
        IWICBitmap* wicBitmap = nullptr;
        if (SUCCEEDED(wicFactory->CreateBitmapFromHICON(icon, &wicBitmap)))
        {
            // CreateBitmapFromHICON 给的是非预乘 BGRA，D2D 在 ALPHA_MODE_IGNORE
            // 目标上会报 D2DERR_UNSUPPORTED_PIXEL_FORMAT；先转成预乘 PBGRA。
            IWICFormatConverter* converter = nullptr;
            if (SUCCEEDED(wicFactory->CreateFormatConverter(&converter)))
            {
                if (SUCCEEDED(converter->Initialize(wicBitmap, GUID_WICPixelFormat32bppPBGRA,
                                                    WICBitmapDitherTypeNone, nullptr, 0.0,
                                                    WICBitmapPaletteTypeCustom)))
                {
                    (void)target->CreateBitmapFromWicBitmap(converter, nullptr, &bitmap);
                }
                converter->Release();
            }
            wicBitmap->Release();
        }
        wicFactory->Release();
    }
    (void)::DestroyIcon(icon);
    return bitmap;
}
}  // namespace

TitleBar::~TitleBar()
{
    if (m_iconBitmap != nullptr)
    {
        m_iconBitmap->Release();
    }
    if (m_closePath != nullptr)
    {
        m_closePath->Release();
    }
    if (m_restorePath != nullptr)
    {
        m_restorePath->Release();
    }
    if (m_maximizePath != nullptr)
    {
        m_maximizePath->Release();
    }
    if (m_minimizePath != nullptr)
    {
        m_minimizePath->Release();
    }
    if (m_textFormat != nullptr)
    {
        m_textFormat->Release();
    }
    if (m_dwriteFactory != nullptr)
    {
        m_dwriteFactory->Release();
    }
}

bool TitleBar::InitializeDeviceIndependent(ID2D1Factory* factory)
{
    if (FAILED(::DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                     reinterpret_cast<IUnknown**>(&m_dwriteFactory))))
    {
        return false;
    }

    // Segoe UI Variable 优先（Win11），不存在则回退 Segoe UI（Win10）。
    const wchar_t* fontFamily = L"Segoe UI";
    IDWriteFontCollection* collection = nullptr;
    if (SUCCEEDED(m_dwriteFactory->GetSystemFontCollection(&collection, FALSE)))
    {
        UINT32 index = 0;
        BOOL exists = FALSE;
        if (SUCCEEDED(collection->FindFamilyName(L"Segoe UI Variable", &index, &exists)) && exists)
        {
            fontFamily = L"Segoe UI Variable";
        }
        collection->Release();
    }
    if (FAILED(m_dwriteFactory->CreateTextFormat(fontFamily, nullptr, DWRITE_FONT_WEIGHT_REGULAR,
                                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                 kCaptionFontSize, L"en-US", &m_textFormat)))
    {
        return false;
    }
    (void)m_textFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    (void)m_textFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    // 量一次文字宽度，供窄窗隐藏判断。
    IDWriteTextLayout* layout = nullptr;
    if (SUCCEEDED(m_dwriteFactory->CreateTextLayout(kProgramName,
                                                    static_cast<UINT32>(::wcslen(kProgramName)),
                                                    m_textFormat, 1000.0f, 100.0f, &layout)))
    {
        DWRITE_TEXT_METRICS metrics{};
        (void)layout->GetMetrics(&metrics);
        m_textWidth = metrics.width;
        layout->Release();
    }

    m_minimizePath = CreateMinimizeGeometry(factory);
    m_maximizePath = CreateMaximizeGeometry(factory);
    m_restorePath = CreateRestoreGeometry(factory);
    m_closePath = CreateCloseGeometry(factory);

    return m_minimizePath != nullptr && m_maximizePath != nullptr &&
           m_restorePath != nullptr && m_closePath != nullptr;
}

bool TitleBar::CreateDeviceResources(ID2D1RenderTarget* target, HINSTANCE instance, UINT dpi)
{
    DiscardDeviceResources();
    // 先记录 dpi：即便下面图标加载失败，布局、命中与绘制仍需按新 dpi 换算像素。
    m_dpi = (dpi != 0) ? dpi : 96;
    if (target == nullptr)
    {
        return false;
    }
    m_iconBitmap = LoadIconBitmap(target, instance, m_dpi);
    return m_iconBitmap != nullptr;
}

void TitleBar::DiscardDeviceResources()
{
    if (m_iconBitmap != nullptr)
    {
        m_iconBitmap->Release();
        m_iconBitmap = nullptr;
    }
}

int TitleBar::HeightPixels() const
{
    return Dpi::DipsToPixels(kHeight, m_dpi);
}

float TitleBar::ToDips(int pixels) const
{
    return static_cast<float>(pixels) / Dpi::ScaleForDpi(m_dpi);
}

TitleBar::PixelRect TitleBar::GetButtonPixelRect(int index, int widthPixels) const
{
    PixelRect rect;
    // 三个按钮靠右紧密相连（#0390/#0396），从左到右依次为最小化、最大化、关闭；
    // 关闭贴窗口最右边。index: 0=Minimize 1=Maximize 2=Close。
    // 全部整数像素运算：index+1 的 left 恒等于 index 的 right，共享边界不重算，
    // 因此无论缩放是多少都不会出现 1px 缝或 1px 重叠。
    const int buttonWidth = Dpi::DipsToPixels(kButtonWidth, m_dpi);
    const int offsetFromRight = (2 - index) * buttonWidth;
    rect.m_right = widthPixels - offsetFromRight;
    rect.m_left = rect.m_right - buttonWidth;
    rect.m_top = 0;
    rect.m_bottom = HeightPixels();
    return rect;
}

void TitleBar::DrawButton(ID2D1RenderTarget* target, ID2D1Brush* brush,
                          const PixelRect& rect, ID2D1PathGeometry* geometry) const
{
    if (geometry == nullptr)
    {
        return;
    }
    // 图形画在 16 DIP 的局部坐标系里（路径点写死在该范围内），缩放仍由渲染目标的
    // DPI 承担；这里只把"整数像素的居中左上角"换成 DIP 做平移。
    const int glyphSize = Dpi::DipsToPixels(kIconSize, m_dpi);
    const int glyphLeft = rect.m_left + (rect.m_right - rect.m_left - glyphSize) / 2;
    const int glyphTop = rect.m_top + (rect.m_bottom - rect.m_top - glyphSize) / 2;
    const D2D1_MATRIX_3X2_F translation =
        D2D1::Matrix3x2F::Translation(ToDips(glyphLeft), ToDips(glyphTop));
    D2D1_MATRIX_3X2_F oldTransform{};
    target->GetTransform(&oldTransform);
    target->SetTransform(translation * oldTransform);
    target->FillGeometry(geometry, brush);
    target->SetTransform(oldTransform);
}

TitleBar::Button TitleBar::ButtonAt(int index)
{
    switch (index)
    {
    case 0:
        return Button::Minimize;
    case 1:
        return Button::Maximize;
    default:
        return Button::Close;
    }
}

int TitleBar::IndexOf(Button button)
{
    switch (button)
    {
    case Button::Minimize:
        return 0;
    case Button::Maximize:
        return 1;
    case Button::Close:
        return 2;
    default:
        return -1;
    }
}

void TitleBar::Draw(ID2D1RenderTarget* target, int widthPixels, bool active, bool maximized,
                    NopeViewTheme::AppTheme theme, Button hovered, Button pressed)
{
    // ③-4b：整条布局先落到整数像素，最后一步才换算成 DIP 交给 D2D。
    const int heightPixels = HeightPixels();
    const int iconSize = Dpi::DipsToPixels(kIconSize, m_dpi);
    const int iconLeft = Dpi::DipsToPixels(kIconLeft, m_dpi);
    const int iconTop = (heightPixels - iconSize) / 2;

    const D2D1_COLOR_F& foreground = active ? NopeViewTheme::Foreground(theme)
                                            : NopeViewTheme::DisabledForeground(theme);
    ID2D1SolidColorBrush* brush = nullptr;
    if (FAILED(target->CreateSolidColorBrush(foreground, &brush)))
    {
        return;
    }

    // ③-3：先铺按钮底板，再画图标与文字，保证底板永远不会盖住图形。
    // 失焦时不给任何 hover/pressed 反馈（#0409）；按下优先于悬停，两者互斥。
    if (active)
    {
        for (int index = 0; index < 3; ++index)
        {
            const Button button = ButtonAt(index);
            const bool isPressed = pressed == button;
            if (!isPressed && hovered != button)
            {
                continue;
            }
            const D2D1_COLOR_F& plate =
                button == Button::Close
                    ? (isPressed ? NopeViewTheme::kClosePressed : NopeViewTheme::kCloseHover)
                    : (isPressed ? NopeViewTheme::PressedBackground(theme)
                                 : NopeViewTheme::HoverBackground(theme));
            brush->SetColor(plate);
            const PixelRect rect = GetButtonPixelRect(index, widthPixels);
            target->FillRectangle(D2D1::RectF(ToDips(rect.m_left), ToDips(rect.m_top),
                                              ToDips(rect.m_right), ToDips(rect.m_bottom)),
                                  brush);
        }
    }

    // 底板用完后把画笔恢复成前景色，供图标与文字使用。
    brush->SetColor(foreground);

    // 图标：左侧垂直居中。目标矩形是整数像素 → 位图 1:1 落格，不会被插值糊化。
    if (m_iconBitmap != nullptr)
    {
        const D2D1_RECT_F iconRect =
            D2D1::RectF(ToDips(iconLeft), ToDips(iconTop), ToDips(iconLeft + iconSize),
                        ToDips(iconTop + iconSize));
        target->DrawBitmap(m_iconBitmap, iconRect);
    }

    // 程序名：紧跟图标右侧；窄窗放不下时隐藏（#0377），保留图标与按钮。
    // 判断与绘制同在像素空间，避免"算出放得下但画出来被裁"。
    const int textGap = Dpi::DipsToPixels(kTextGap, m_dpi);
    const int textLeft = iconLeft + iconSize + textGap;
    const int textWidth = Dpi::DipsToPixels(m_textWidth, m_dpi);
    const int buttonWidth = Dpi::DipsToPixels(kButtonWidth, m_dpi);
    const int buttonsLeft = widthPixels - 3 * buttonWidth;
    if (textLeft + textWidth <= buttonsLeft)
    {
        const D2D1_RECT_F textRect = D2D1::RectF(ToDips(textLeft), 0.0f,
                                                 ToDips(textLeft + textWidth + 2),
                                                 ToDips(heightPixels));
        target->DrawTextW(kProgramName, static_cast<UINT32>(::wcslen(kProgramName)),
                          m_textFormat, textRect, brush);
    }

    // 三个按钮的图标：最小化 → 最大化/还原 → 关闭。
    // 关闭键有底板（红）时改用白叉——#0366 的系统惯例包含白叉，红底深叉对比度
    // 仅约 2.7:1，低于图形可读性下限；其余按钮严格遵循 #0418（图标不变色）。
    for (int index = 0; index < 3; ++index)
    {
        const Button button = ButtonAt(index);
        const bool hasPlate = active && (pressed == button || hovered == button);
        brush->SetColor(hasPlate && button == Button::Close ? NopeViewTheme::kCloseGlyph
                                                            : foreground);
        ID2D1PathGeometry* geometry = nullptr;
        switch (button)
        {
        case Button::Minimize:
            geometry = m_minimizePath;
            break;
        case Button::Maximize:
            geometry = maximized ? m_restorePath : m_maximizePath;
            break;
        default:
            geometry = m_closePath;
            break;
        }
        DrawButton(target, brush, GetButtonPixelRect(index, widthPixels), geometry);
    }

    brush->Release();
}

TitleBar::Button TitleBar::HitTest(int x, int y, int widthPixels) const
{
    if (y < 0 || y >= HeightPixels())
    {
        return Button::None;
    }
    for (int index = 0; index < 3; ++index)
    {
        const PixelRect rect = GetButtonPixelRect(index, widthPixels);
        if (x >= rect.m_left && x < rect.m_right)
        {
            switch (index)
            {
            case 0:
                return Button::Minimize;
            case 1:
                return Button::Maximize;
            default:
                return Button::Close;
            }
        }
    }
    return Button::None;
}

bool TitleBar::IsInTitleBar(int x, int y, int widthPixels) const
{
    return y >= 0 && y < HeightPixels() && x >= 0 && x < widthPixels &&
           HitTest(x, y, widthPixels) == Button::None;
}

}  // namespace NopeView
