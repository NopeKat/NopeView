// ③-2：自绘标题栏。负责标题栏的布局、矢量图标、文字与命中测试。
// 绘制全部落在客户区顶部的一条内，窗口边框/圆角/阴影仍由系统负责。
// ③-4：尺寸为写死的 DIP 常量，DPI 缩放由渲染目标承担；资源拆成"设备无关"
//（路径/文字格式）与"设备相关"（图标位图）两套，后者可随 DPI 变化或设备丢失重建。
// ③-4b：布局以物理像素为唯一真相——接口收像素、内部整数像素边界，绘制时才转 DIP。
// ③-4c：分两层收敛。DPI → 像素只在 UpdateMetrics 换算一次；布局只有 ComputeLayout
// 一个出口，绘制与命中都消费同一份 Layout，不再各自现算公式。
#pragma once

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>

#include "theme.h"

namespace NopeView
{

class TitleBar
{
public:
    enum class Button
    {
        None,
        Minimize,
        Maximize,
        Close,
    };

    // 整数像素矩形。整个类的对外接口与内部布局都用它，不做浮点取整。
    struct PixelRect
    {
        int m_left = 0;
        int m_top = 0;
        int m_right = 0;
        int m_bottom = 0;
    };

    // 一条标题栏的完整布局。相邻元素的边界共享同一个整数：
    // 前一个的 left 直接作为后一个的 right，因此永远没有 1px 缝或 1px 重叠。
    struct Layout
    {
        static constexpr int kButtonCount = 3;
        PixelRect m_buttons[kButtonCount]{};  // 0=Minimize 1=Maximize 2=Close
        PixelRect m_icon{};
        PixelRect m_text{};
        bool m_showText = false;
    };

    // 绘制入参：把原先散在七个参数里的视觉状态收成一个值。
    struct VisualState
    {
        bool m_active = false;
        bool m_maximized = false;
        NopeViewTheme::AppTheme m_theme = NopeViewTheme::AppTheme::Light;
        Button m_hovered = Button::None;
        Button m_pressed = Button::None;
    };

    // DIP 设计值，与 DPI 无关；由 m_metrics 在 DPI 变化时换算成整数像素。
    static constexpr float kHeightDips = 32.0f;
    static constexpr float kButtonWidthDips = 46.0f;
    static constexpr float kIconSizeDips = 16.0f;
    static constexpr float kIconLeftDips = 11.0f;
    static constexpr float kTextGapDips = 8.0f;

    TitleBar();
    ~TitleBar();

    TitleBar(const TitleBar&) = delete;
    TitleBar& operator=(const TitleBar&) = delete;

    // 设备无关资源：三个按钮的 path geometry、DirectWrite 工厂与文字格式。
    // 只需成功调用一次，设备丢失时不必重建。
    bool InitializeDeviceIndependent(ID2D1Factory* factory);

    // 设备相关资源：标题栏图标位图。按 dpi 换算出目标像素尺寸后从 ico 里挑对应条目。
    // 可重复调用（DPI 变化、设备丢失后重建）；内部先释放旧位图。
    // 同时记录 dpi 并刷新派生尺寸——布局与命中测试的像素换算都依赖它。
    bool CreateDeviceResources(ID2D1RenderTarget* target, HINSTANCE instance, UINT dpi);

    // 丢弃设备相关资源（只释放图标位图，路径与文字格式保留）。
    void DiscardDeviceResources();

    // 标题栏高度（物理像素）。
    int HeightPixels() const { return m_metrics.m_height; }

    // 布局唯一出口：给定客户区宽度（物理像素），算出全部整数像素边界。
    Layout ComputeLayout(int widthPixels) const;

    // 在客户区坐标系绘制标题栏，左上角 (0,0)，宽度为物理像素。
    void Draw(ID2D1RenderTarget* target, int widthPixels, const VisualState& visual);

    // 命中测试（坐标与宽度均为物理像素，与鼠标消息同量纲，无需换算）。
    Button HitTest(int x, int y, int widthPixels) const;
    // 是否落在标题栏（不含按钮）区域——供拖动/双击使用（物理像素）。
    bool IsInTitleBar(int x, int y, int widthPixels) const;

private:
    // DPI 派生量：只在 dpi 或文字宽度变化时重算一次，布局本身全是整数加减。
    struct Metrics
    {
        int m_height = 32;
        int m_buttonWidth = 46;
        int m_iconSize = 16;
        int m_iconLeft = 11;
        int m_textGap = 8;
        int m_textWidth = 0;
        int m_textRightPad = 2;
    };

    void UpdateMetrics();
    // 像素 → DIP（只用于喂 D2D）。像素是整数、倍数是 dpi/96，乘回去精确落回整数像素。
    float ToDips(int pixels) const;
    D2D1_RECT_F ToDipsRect(const PixelRect& rect) const;

    // 以下四个绘制步骤共享同一份 Layout，各自只管一件事。
    void DrawPlates(ID2D1RenderTarget* target, ID2D1SolidColorBrush* brush,
                    const Layout& layout, const VisualState& visual) const;
    void DrawIcon(ID2D1RenderTarget* target, const Layout& layout) const;
    void DrawCaption(ID2D1RenderTarget* target, ID2D1SolidColorBrush* brush,
                     const Layout& layout) const;
    void DrawGlyphs(ID2D1RenderTarget* target, ID2D1SolidColorBrush* brush,
                    const Layout& layout, const VisualState& visual,
                    const D2D1_COLOR_F& foreground) const;
    void DrawGlyph(ID2D1RenderTarget* target, ID2D1Brush* brush,
                   const PixelRect& rect, ID2D1PathGeometry* geometry) const;

    ID2D1PathGeometry* GlyphFor(Button button, bool maximized) const;
    // 索引 ↔ 枚举的唯一映射；绘制与命中都从这里取，不再各写一份 switch。
    static Button ButtonAt(int index);

    IDWriteFactory* m_dwriteFactory = nullptr;
    IDWriteTextFormat* m_textFormat = nullptr;
    ID2D1PathGeometry* m_minimizePath = nullptr;
    ID2D1PathGeometry* m_maximizePath = nullptr;
    ID2D1PathGeometry* m_restorePath = nullptr;
    ID2D1PathGeometry* m_closePath = nullptr;
    ID2D1Bitmap* m_iconBitmap = nullptr;

    UINT m_dpi = 96;
    float m_textWidthDips = 0.0f;
    Metrics m_metrics;
};

}  // namespace NopeView
