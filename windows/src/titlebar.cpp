// ③-2：自绘标题栏实现。图标/按钮全部用 D2D path geometry 矢量绘制，
// 程序名用 DirectWrite（Segoe UI Variable 按字号选档，Win10 回退 Segoe UI）。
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
constexpr float kCaptionFontSize = 12.0f;  // Fluent 2 Caption
// 文字右端留一点余量，避免最后一个字贴到按钮区被视觉挤压。
constexpr float kTextRightPadDips = 2.0f;

// Win11 的 Segoe UI Variable 家族按字号分三档，各自针对对应尺寸做过优化：
// Small ≤12 DIP、Text 13~18 DIP、Display ≥20 DIP（Fluent 2 排版口径）。
// DirectWrite 不会按字号自动挑，需代码按字号选具体家族名。
// 分界点在不同版本间有细微差异（Small 12 及以下 / Text 至 18 / Display 20 起），
// 这里取 Fluent 的宽区间口径。
const wchar_t* SelectVariableFontFamily(float fontSizeDips)
{
    if (fontSizeDips <= 12.0f) return L"Segoe UI Variable Small";
    if (fontSizeDips <= 18.0f) return L"Segoe UI Variable Text";
    return L"Segoe UI Variable Display";
}

void AddQuad(ID2D1GeometrySink* sink, float x1, float y1, float x2, float y2,
             float x3, float y3, float x4, float y4)
{
    sink->BeginFigure(D2D1::Point2F(x1, y1), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(x2, y2));
    sink->AddLine(D2D1::Point2F(x3, y3));
    sink->AddLine(D2D1::Point2F(x4, y4));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
}

// 圆角空心方框：外框顺时针走四段弧，内框逆时针走直线，ALTERNATE 填充挖空。
// 圆角半径用 DIP；内框不倒圆（1 DIP 描边下内半径为 0）。
void AddRoundedHollowRect(ID2D1GeometrySink* sink, float left, float top, float right,
                          float bottom, float thickness, float radius)
{
    D2D1_ARC_SEGMENT arc{};
    arc.size = D2D1::SizeF(radius, radius);
    arc.rotationAngle = 0.0f;
    arc.sweepDirection = D2D1_SWEEP_DIRECTION_CLOCKWISE;
    arc.arcSize = D2D1_ARC_SIZE_SMALL;

    sink->BeginFigure(D2D1::Point2F(left + radius, top), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(right - radius, top));
    arc.point = D2D1::Point2F(right, top + radius);
    sink->AddArc(arc);
    sink->AddLine(D2D1::Point2F(right, bottom - radius));
    arc.point = D2D1::Point2F(right - radius, bottom);
    sink->AddArc(arc);
    sink->AddLine(D2D1::Point2F(left + radius, bottom));
    arc.point = D2D1::Point2F(left, bottom - radius);
    sink->AddArc(arc);
    sink->AddLine(D2D1::Point2F(left, top + radius));
    arc.point = D2D1::Point2F(left + radius, top);
    sink->AddArc(arc);
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);

    const float innerLeft = left + thickness;
    const float innerTop = top + thickness;
    const float innerRight = right - thickness;
    const float innerBottom = bottom - thickness;
    sink->BeginFigure(D2D1::Point2F(innerLeft, innerTop), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(innerLeft, innerBottom));
    sink->AddLine(D2D1::Point2F(innerRight, innerBottom));
    sink->AddLine(D2D1::Point2F(innerRight, innerTop));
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
    // 一条横条：8×1 DIP，居中（y 7.5~8.5）。尺寸与位置照 Edge 标题栏实测
    // （200% 下 16×2 像素）对齐。
    AddQuad(sink, 4.0f, 7.5f, 12.0f, 7.5f, 12.0f, 8.5f, 4.0f, 8.5f);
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
    // 外框 8×8 DIP（200% 下 16×16 像素，与 Edge 的最大化图标实测一致），
    // 描边 1 DIP、外角半径 1 DIP（#0680）。
    AddRoundedHollowRect(sink, 4.0f, 4.0f, 12.0f, 12.0f, 1.0f, 1.0f);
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
    // 前框 7×7 DIP、边框 1 DIP、外角半径 1 DIP；后框往前框右上方错开 1.5 DIP，
    // 且只画上边与右边（Edge 里后框的左边和下边被前框盖住，画成 L 形不会多线）。
    // 用 7 DIP 而不是 6.5：6.5 的左右边落在 4.75 DIP，200% 下压在半像素上，
    // 栅格化后变成「1 像素实心 + 两侧半透明」，与其余 1 DIP 笔画不一致；
    // 7 DIP 的四条边都落在整像素上，实测四边都是 2 像素实心（#0681）。
    AddRoundedHollowRect(sink, 4.5f, 5.5f, 11.5f, 12.5f, 1.0f, 1.0f);
    AddQuad(sink, 5.5f, 4.0f, 12.5f, 4.0f, 12.5f, 5.0f, 5.5f, 5.0f);
    // 后框右边必须紧挨前框右边、不能压上去：ALTERNATE 填充下两图重叠会互相抵消，
    // 曾把前框右边 2 像素吃掉 1 像素，只剩 1 像素实心（#0681）。
    AddQuad(sink, 11.5f, 5.0f, 12.5f, 5.0f, 12.5f, 11.0f, 11.5f, 11.0f);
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
    // 两条斜线组成 X，跨 7 DIP、垂直笔画宽 1 DIP（轴向量 0.7）。
    // 两笔的顶点顺序必须同向：反向时 WINDING 会把中心重叠处算成 0，叉中间出现一个洞。
    sink->SetFillMode(D2D1_FILL_MODE_WINDING);
    AddQuad(sink, 3.8f, 5.2f, 5.2f, 3.8f, 12.2f, 10.8f, 10.8f, 12.2f);
    AddQuad(sink, 5.2f, 12.2f, 3.8f, 10.8f, 10.8f, 3.8f, 12.2f, 5.2f);
    (void)sink->Close();
    sink->Release();
    return geometry;
}

// 从 ico 资源取图标，转成 D2D 位图。WIC 走已初始化的 COM。
// ③-4：目标像素 = 16 DIP × 缩放（20/24/28/32…）。ico 里已备好对应条目，
// LoadImage 会挑"不小于请求尺寸的最小条目"，100%～200% 都拿到原生像素、无需放大。
ID2D1Bitmap* LoadIconBitmap(ID2D1RenderTarget* target, HINSTANCE instance, UINT dpi)
{
    const int pixelSize = Dpi::DipsToPixels(TitleBar::kIconSizeDips, dpi);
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

TitleBar::TitleBar()
{
    // 构造即给出 96 DPI 的派生尺寸，保证 CreateDeviceResources 之前的
    // HeightPixels() / HitTest() 也有有效值（例如 WM_CREATE 阶段的边框计算）。
    UpdateMetrics();
}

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

void TitleBar::UpdateMetrics()
{
    // 全类唯一的 DIP → 像素换算点。之后布局与命中都是整数运算。
    m_metrics.m_height = Dpi::DipsToPixels(kHeightDips, m_dpi);
    m_metrics.m_buttonWidth = Dpi::DipsToPixels(kButtonWidthDips, m_dpi);
    m_metrics.m_iconSize = Dpi::DipsToPixels(kIconSizeDips, m_dpi);
    m_metrics.m_iconLeft = Dpi::DipsToPixels(kIconLeftDips, m_dpi);
    m_metrics.m_textGap = Dpi::DipsToPixels(kTextGapDips, m_dpi);
    m_metrics.m_textWidth = Dpi::DipsToPixels(m_textWidthDips, m_dpi);
    m_metrics.m_textRightPad = Dpi::DipsToPixels(kTextRightPadDips, m_dpi);
    m_metrics.m_glyphBox = Dpi::DipsToPixels(kGlyphBoxDips, m_dpi);
}

bool TitleBar::InitializeDeviceIndependent(ID2D1Factory* factory)
{
    if (FAILED(::DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                     reinterpret_cast<IUnknown**>(&m_dwriteFactory))))
    {
        return false;
    }

    // 按当前字号选 Segoe UI Variable 的对应档位（Win11 原生可变字体），
    // 家族不存在则回退 Segoe UI（Win10）。12 DIP 命中 Small，正文 13~18 命中 Text，
    // 大标题 ≥20 命中 Display。家族名是三个独立条目，没有单独的 "Segoe UI Variable"。
    const wchar_t* fontFamily = L"Segoe UI";
    IDWriteFontCollection* collection = nullptr;
    if (SUCCEEDED(m_dwriteFactory->GetSystemFontCollection(&collection, FALSE)))
    {
        const wchar_t* preferred = SelectVariableFontFamily(kCaptionFontSize);
        UINT32 index = 0;
        BOOL exists = FALSE;
        if (SUCCEEDED(collection->FindFamilyName(preferred, &index, &exists)) && exists)
        {
            fontFamily = preferred;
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

    // 量一次文字宽度（DIP 存储，像素宽度由 UpdateMetrics 按 DPI 换算）。
    IDWriteTextLayout* layout = nullptr;
    if (SUCCEEDED(m_dwriteFactory->CreateTextLayout(kProgramName,
                                                    static_cast<UINT32>(::wcslen(kProgramName)),
                                                    m_textFormat, 1000.0f, 100.0f, &layout)))
    {
        DWRITE_TEXT_METRICS metrics{};
        (void)layout->GetMetrics(&metrics);
        m_textWidthDips = metrics.width;
        layout->Release();
        UpdateMetrics();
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
    // 先记录 dpi 并刷新派生尺寸：即便下面图标加载失败，布局、命中与绘制仍需按新 dpi 换算。
    m_dpi = (dpi != 0) ? dpi : 96;
    UpdateMetrics();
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

float TitleBar::ToDips(int pixels) const
{
    return static_cast<float>(pixels) / Dpi::ScaleForDpi(m_dpi);
}

D2D1_RECT_F TitleBar::ToDipsRect(const PixelRect& rect) const
{
    return D2D1::RectF(ToDips(rect.m_left), ToDips(rect.m_top),
                       ToDips(rect.m_right), ToDips(rect.m_bottom));
}

TitleBar::Layout TitleBar::ComputeLayout(int widthPixels) const
{
    Layout layout;

    // 三个按钮靠右紧密相连（#0390/#0396），从左到右依次为最小化、最大化、关闭。
    // 边界只在累加时算一次：下一个按钮的 right 直接取上一个的 left，
    // 所以任意缩放下都不会出现 1px 缝或 1px 重叠——这是结构保证，不是除法巧合。
    int right = widthPixels;
    for (int index = Layout::kButtonCount - 1; index >= 0; --index)
    {
        PixelRect& rect = layout.m_buttons[index];
        rect.m_right = right;
        rect.m_left = right - m_metrics.m_buttonWidth;
        rect.m_top = 0;
        rect.m_bottom = m_metrics.m_height;
        right = rect.m_left;
    }

    // 图标：左侧垂直居中。
    const int iconTop = (m_metrics.m_height - m_metrics.m_iconSize) / 2;
    layout.m_icon.m_left = m_metrics.m_iconLeft;
    layout.m_icon.m_top = iconTop;
    layout.m_icon.m_right = m_metrics.m_iconLeft + m_metrics.m_iconSize;
    layout.m_icon.m_bottom = iconTop + m_metrics.m_iconSize;

    // 程序名：紧跟图标右侧；窄窗放不下时隐藏（#0377），保留图标与按钮。
    const int textLeft = m_metrics.m_iconLeft + m_metrics.m_iconSize + m_metrics.m_textGap;
    layout.m_text.m_left = textLeft;
    layout.m_text.m_top = 0;
    layout.m_text.m_right = textLeft + m_metrics.m_textWidth + m_metrics.m_textRightPad;
    layout.m_text.m_bottom = m_metrics.m_height;
    layout.m_showText = (textLeft + m_metrics.m_textWidth) <= layout.m_buttons[0].m_left;

    return layout;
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

ID2D1PathGeometry* TitleBar::GlyphFor(Button button, bool maximized) const
{
    switch (button)
    {
    case Button::Minimize:
        return m_minimizePath;
    case Button::Maximize:
        return maximized ? m_restorePath : m_maximizePath;
    case Button::Close:
        return m_closePath;
    default:
        return nullptr;
    }
}

void TitleBar::DrawGlyph(ID2D1RenderTarget* target, ID2D1Brush* brush,
                         const PixelRect& rect, ID2D1PathGeometry* geometry) const
{
    if (geometry == nullptr)
    {
        return;
    }
    // 图形画在 kGlyphBoxDips 的局部坐标系里（路径点写死在该范围内），缩放仍由渲染
    // 目标的 DPI 承担；这里只把"整数像素的居中左上角"换成 DIP 做平移。
    const int glyphSize = m_metrics.m_glyphBox;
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

bool TitleBar::HasPlate(const VisualState& visual, Button button)
{
    // #0409：失焦时不给任何 hover/pressed 反馈；按下优先于悬停，两者互斥。
    return visual.m_active && (visual.m_pressed == button || visual.m_hovered == button);
}

void TitleBar::DrawPlates(ID2D1RenderTarget* target, ID2D1SolidColorBrush* brush,
                          const Layout& layout, const VisualState& visual) const
{
    for (int index = 0; index < Layout::kButtonCount; ++index)
    {
        const Button button = ButtonAt(index);
        if (!HasPlate(visual, button))
        {
            continue;
        }
        const bool isPressed = visual.m_pressed == button;
        const D2D1_COLOR_F& plate =
            button == Button::Close
                ? (isPressed ? NopeViewTheme::kClosePressed : NopeViewTheme::kCloseHover)
                : (isPressed ? NopeViewTheme::PressedBackground(visual.m_theme)
                             : NopeViewTheme::HoverBackground(visual.m_theme));
        brush->SetColor(plate);
        target->FillRectangle(ToDipsRect(layout.m_buttons[index]), brush);
    }
}

void TitleBar::DrawIcon(ID2D1RenderTarget* target, const Layout& layout) const
{
    // 目标矩形是整数像素 → 位图 1:1 落格，不会被插值糊化。
    if (m_iconBitmap == nullptr)
    {
        return;
    }
    target->DrawBitmap(m_iconBitmap, ToDipsRect(layout.m_icon));
}

void TitleBar::DrawCaption(ID2D1RenderTarget* target, ID2D1SolidColorBrush* brush,
                           const Layout& layout) const
{
    if (!layout.m_showText || m_textFormat == nullptr)
    {
        return;
    }
    target->DrawTextW(kProgramName, static_cast<UINT32>(::wcslen(kProgramName)),
                      m_textFormat, ToDipsRect(layout.m_text), brush);
}

void TitleBar::DrawGlyphs(ID2D1RenderTarget* target, ID2D1SolidColorBrush* brush,
                          const Layout& layout, const VisualState& visual,
                          const D2D1_COLOR_F& foreground) const
{
    // 关闭键有底板（红）时改用白叉——#0366 的系统惯例包含白叉，红底深叉对比度
    // 仅约 2.7:1，低于图形可读性下限；其余按钮严格遵循 #0418（图标不变色）。
    for (int index = 0; index < Layout::kButtonCount; ++index)
    {
        const Button button = ButtonAt(index);
        const bool hasPlate = HasPlate(visual, button);
        brush->SetColor(hasPlate && button == Button::Close ? NopeViewTheme::kCloseGlyph
                                                            : foreground);
        DrawGlyph(target, brush, layout.m_buttons[index],
                  GlyphFor(button, visual.m_maximized));
    }
}

void TitleBar::Draw(ID2D1RenderTarget* target, int widthPixels, const VisualState& visual)
{
    if (target == nullptr)
    {
        return;
    }
    // 整条布局先落到整数像素，最后一步才换算成 DIP 交给 D2D。
    const Layout layout = ComputeLayout(widthPixels);

    const D2D1_COLOR_F& foreground = visual.m_active
                                         ? NopeViewTheme::Foreground(visual.m_theme)
                                         : NopeViewTheme::DisabledForeground(visual.m_theme);
    ID2D1SolidColorBrush* brush = nullptr;
    if (FAILED(target->CreateSolidColorBrush(foreground, &brush)))
    {
        return;
    }

    // 先铺按钮底板，再画图标与文字，保证底板永远不会盖住图形。
    DrawPlates(target, brush, layout, visual);
    // 底板用完后把画笔恢复成前景色，供图标与文字使用。
    brush->SetColor(foreground);
    DrawIcon(target, layout);
    DrawCaption(target, brush, layout);
    DrawGlyphs(target, brush, layout, visual, foreground);

    brush->Release();
}

TitleBar::HitResult TitleBar::HitTest(int x, int y, int widthPixels) const
{
    HitResult result;
    if (x < 0 || y < 0 || y >= m_metrics.m_height)
    {
        return result;
    }
    result.m_inBand = true;
    const Layout layout = ComputeLayout(widthPixels);
    for (int index = 0; index < Layout::kButtonCount; ++index)
    {
        const PixelRect& rect = layout.m_buttons[index];
        if (x >= rect.m_left && x < rect.m_right)
        {
            result.m_button = ButtonAt(index);
            return result;
        }
    }
    return result;
}

}  // namespace NopeView
