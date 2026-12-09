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

// Win11 的 Segoe UI Variable 家族按字号分三档，各自针对对应尺寸做过优化。
// 分档口径（用户指定）：<12 DIP → Small，12~24 DIP（含两端）→ Text，>24 DIP → Display。
// DirectWrite 不会按字号自动挑，需代码按字号选具体家族名。
const wchar_t* SelectVariableFontFamily(float fontSizeDips)
{
    if (fontSizeDips < 12.0f) return L"Segoe UI Variable Small";
    if (fontSizeDips <= 24.0f) return L"Segoe UI Variable Text";
    return L"Segoe UI Variable Display";
}

// 四个按钮的墨迹母版是 .assets/icons-window/ 下的 SVG，viewBox 统一 64×64。
// 路径顶点原样照抄 SVG 的坐标，只在取点时乘 16/64 映射到 16×16 DIP 的图形框
// （kGlyphBoxDips）。保留 SVG 原始数值便于和母版逐点核对，不做人工近似。
constexpr float kSvgScale = 16.0f / 64.0f;

D2D1_POINT_2F SvgPoint(float x, float y)
{
    return D2D1::Point2F(x * kSvgScale, y * kSvgScale);
}

// Restore.svg 带 transform="translate(0,64) scale(1,-1)"：源路径按数学坐标
// （y 向上）书写，这里在取点时直接翻成屏幕方向（y 向下），等效于应用该 transform。
D2D1_POINT_2F SvgPointFlippedY(float x, float y)
{
    return SvgPoint(x, 64.0f - y);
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
    // Minimize.svg：一条两端微圆的横条，SVG 坐标 x=8..56、y=30..34（1 DIP 粗）。
    // SVG 默认 fill-rule=nonzero，对应 D2D 的 WINDING。
    sink->SetFillMode(D2D1_FILL_MODE_WINDING);
    sink->BeginFigure(SvgPoint(8.0f, 32.0f), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(8.0f, 30.895406f), SvgPoint(8.895429f, 30.0f), SvgPoint(10.0f, 30.0f)));
    sink->AddLine(SvgPoint(54.0f, 30.0f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(55.104594f, 30.0f), SvgPoint(56.0f, 30.895406f), SvgPoint(56.0f, 32.0f)));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(56.0f, 33.104594f), SvgPoint(55.104594f, 34.0f), SvgPoint(54.0f, 34.0f)));
    sink->AddLine(SvgPoint(10.0f, 34.0f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(8.895429f, 34.0f), SvgPoint(8.0f, 33.104594f), SvgPoint(8.0f, 32.0f)));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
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
    // Maximize.svg：外框 8..56、内框 12..52，1 DIP 描边；两个 figure 方向相反，
    // WINDING（nonzero）下内框被挖空，正是 SVG 原图的渲染结果。
    sink->SetFillMode(D2D1_FILL_MODE_WINDING);
    sink->BeginFigure(SvgPoint(8.0f, 15.333333f), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(8.0f, 11.28324f), SvgPoint(11.28324f, 8.0f), SvgPoint(15.333333f, 8.0f)));
    sink->AddLine(SvgPoint(48.666667f, 8.0f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(52.7168f, 8.0f), SvgPoint(56.0f, 11.28324f), SvgPoint(56.0f, 15.333333f)));
    sink->AddLine(SvgPoint(56.0f, 48.666667f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(56.0f, 52.7168f), SvgPoint(52.7168f, 56.0f), SvgPoint(48.666667f, 56.0f)));
    sink->AddLine(SvgPoint(15.333333f, 56.0f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(11.28324f, 56.0f), SvgPoint(8.0f, 52.7168f), SvgPoint(8.0f, 48.666667f)));
    sink->AddLine(SvgPoint(8.0f, 15.333333f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);

    sink->BeginFigure(SvgPoint(15.333333f, 12.0f), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(13.4924f, 12.0f), SvgPoint(12.0f, 13.4924f), SvgPoint(12.0f, 15.333333f)));
    sink->AddLine(SvgPoint(12.0f, 48.666667f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(12.0f, 50.5076f), SvgPoint(13.4924f, 52.0f), SvgPoint(15.333333f, 52.0f)));
    sink->AddLine(SvgPoint(48.666667f, 52.0f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(50.5076f, 52.0f), SvgPoint(52.0f, 50.5076f), SvgPoint(52.0f, 48.666667f)));
    sink->AddLine(SvgPoint(52.0f, 15.333333f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(52.0f, 13.4924f), SvgPoint(50.5076f, 12.0f), SvgPoint(48.666667f, 12.0f)));
    sink->AddLine(SvgPoint(15.333333f, 12.0f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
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
    // Restore.svg：三个 figure（前框外、前框内、后框），源路径 y 向上，逐点翻转。
    // 前框内外方向相反，WINDING 下挖空；后框是独立闭合路径，不与前框重叠。
    sink->SetFillMode(D2D1_FILL_MODE_WINDING);
    sink->BeginFigure(SvgPointFlippedY(17.99983313f, 8.0f), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddBezier(D2D1::BezierSegment(
        SvgPointFlippedY(12.47708529f, 8.0f), SvgPointFlippedY(8.0f, 12.4771974f),
        SvgPointFlippedY(8.0f, 18.00008354f)));
    sink->AddLine(SvgPointFlippedY(8.0f, 38.00025063f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPointFlippedY(8.0f, 43.52309677f), SvgPointFlippedY(12.47708529f, 48.00033417f),
        SvgPointFlippedY(17.99983313f, 48.00033417f)));
    sink->AddLine(SvgPointFlippedY(37.99949938f, 48.00033417f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPointFlippedY(43.52220722f, 48.00033417f), SvgPointFlippedY(47.99933251f, 43.52309677f),
        SvgPointFlippedY(47.99933251f, 38.00025063f)));
    sink->AddLine(SvgPointFlippedY(47.99933251f, 18.00008354f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPointFlippedY(47.99933251f, 12.4771974f), SvgPointFlippedY(43.52220722f, 8.0f),
        SvgPointFlippedY(37.99949938f, 8.0f)));
    sink->AddLine(SvgPointFlippedY(17.99983313f, 8.0f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);

    sink->BeginFigure(SvgPointFlippedY(11.99993325f, 18.00008354f), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddBezier(D2D1::BezierSegment(
        SvgPointFlippedY(11.99993325f, 14.68633586f), SvgPointFlippedY(14.68616842f, 12.00003342f),
        SvgPointFlippedY(17.99983313f, 12.00003342f)));
    sink->AddLine(SvgPointFlippedY(37.99949938f, 12.00003342f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPointFlippedY(41.31304409f, 12.00003342f), SvgPointFlippedY(43.99939926f, 14.68633586f),
        SvgPointFlippedY(43.99939926f, 18.00008354f)));
    sink->AddLine(SvgPointFlippedY(43.99939926f, 38.00025063f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPointFlippedY(43.99939926f, 41.31387831f), SvgPointFlippedY(41.31304409f, 44.00030075f),
        SvgPointFlippedY(37.99949938f, 44.00030075f)));
    sink->AddLine(SvgPointFlippedY(17.99983313f, 44.00030075f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPointFlippedY(14.68616842f, 44.00030075f), SvgPointFlippedY(11.99993325f, 41.31387831f),
        SvgPointFlippedY(11.99993325f, 38.00025063f)));
    sink->AddLine(SvgPointFlippedY(11.99993325f, 18.00008354f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);

    sink->BeginFigure(SvgPointFlippedY(26.00041962f, 56.000001f), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddBezier(D2D1::BezierSegment(
        SvgPointFlippedY(22.72883421f, 56.000001f), SvgPointFlippedY(19.82420268f, 54.42918788f),
        SvgPointFlippedY(17.99983313f, 51.99996758f)));
    sink->AddLine(SvgPointFlippedY(40.000266f, 51.99996758f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPointFlippedY(46.62735541f, 51.99996758f), SvgPointFlippedY(52.00006575f, 46.6275227f),
        SvgPointFlippedY(52.00006575f, 40.00002733f)));
    sink->AddLine(SvgPointFlippedY(52.00006575f, 17.99912353f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPointFlippedY(54.42882522f, 19.82353878f), SvgPointFlippedY(55.999999f, 22.72824304f),
        SvgPointFlippedY(55.999999f, 25.99991037f)));
    sink->AddLine(SvgPointFlippedY(55.999999f, 40.00002733f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPointFlippedY(55.999999f, 48.83674116f), SvgPointFlippedY(48.83651854f, 56.000001f),
        SvgPointFlippedY(40.000266f, 56.000001f)));
    sink->AddLine(SvgPointFlippedY(26.00041962f, 56.000001f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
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
    // Close.svg：单一闭合 figure，两个圆角端点 + 四条斜边，中心不会出洞。
    sink->SetFillMode(D2D1_FILL_MODE_WINDING);
    sink->BeginFigure(SvgPoint(11.41425936f, 8.5857945f), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(10.63319665f, 7.80473514f), SvgPoint(9.36686094f, 7.80473514f),
        SvgPoint(8.58579823f, 8.5857945f)));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(7.80473453f, 9.36685285f), SvgPoint(7.80473453f, 10.63318153f),
        SvgPoint(8.58579823f, 11.41423988f)));
    sink->AddLine(SvgPoint(29.17186692f, 32.00016798f));
    sink->AddLine(SvgPoint(8.58623824f, 52.58577608f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(7.80517453f, 53.36671443f), SvgPoint(7.80517453f, 54.63312311f),
        SvgPoint(8.58623824f, 55.41419546f)));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(9.36728794f, 56.19526682f), SvgPoint(10.63363666f, 56.19526682f),
        SvgPoint(11.41469936f, 55.41419546f)));
    sink->AddLine(SvgPoint(32.00030205f, 34.82858737f));
    sink->AddLine(SvgPoint(52.58535773f, 55.41352846f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(53.36643443f, 56.19460081f), SvgPoint(54.63271616f, 56.19460081f),
        SvgPoint(55.41379286f, 55.41352846f)));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(56.19486956f, 54.63245611f), SvgPoint(56.19486956f, 53.36618143f),
        SvgPoint(55.41379286f, 52.58510907f)));
    sink->AddLine(SvgPoint(34.82873718f, 32.00016798f));
    sink->AddLine(SvgPoint(55.41419287f, 11.41489389f));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(56.19526956f, 10.63383453f), SvgPoint(56.19526956f, 9.36749285f),
        SvgPoint(55.41419287f, 8.5864475f)));
    sink->AddBezier(D2D1::BezierSegment(
        SvgPoint(54.63311616f, 7.80538915f), SvgPoint(53.36683444f, 7.80538915f),
        SvgPoint(52.58575773f, 8.5864475f)));
    sink->AddLine(SvgPoint(32.00030205f, 29.17174859f));
    sink->AddLine(SvgPoint(11.41425936f, 8.5857945f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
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
    // 家族不存在则回退 Segoe UI（Win10）。<12 命中 Small，12~24（含）命中 Text，
    // >24 命中 Display；当前标题栏 12 DIP 命中 Text。家族名是三个独立条目，
    // 没有单独的 "Segoe UI Variable"。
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
