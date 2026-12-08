// ③-2：自绘标题栏。负责标题栏的布局、矢量图标、文字与命中测试。
// 绘制全部落在客户区顶部的一条内，窗口边框/圆角/阴影仍由系统负责。
// ③-4：尺寸改为写死的 DIP 常量，DPI 缩放由渲染目标承担；资源拆成"设备无关"
//（路径/文字格式）与"设备相关"（图标位图）两套，后者可随 DPI 变化或设备丢失重建。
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

    // ③-4：写死的 DIP 尺寸。100%~200% 缩放都由渲染目标的 DPI 自动放大，
    // 这几个值在 DIP 空间恒定，因此不再依赖 GetSystemMetrics。
    static constexpr float kHeight = 32.0f;
    static constexpr float kButtonWidth = 46.0f;
    static constexpr float kIconSize = 16.0f;

    TitleBar() = default;
    ~TitleBar();

    TitleBar(const TitleBar&) = delete;
    TitleBar& operator=(const TitleBar&) = delete;

    // 设备无关资源：三个按钮的 path geometry、DirectWrite 工厂与文字格式。
    // 只需成功调用一次，设备丢失时不必重建。
    bool InitializeDeviceIndependent(ID2D1Factory* factory);

    // 设备相关资源：标题栏图标位图。按 dpi 换算出目标像素尺寸后从 ico 里挑对应条目。
    // 可重复调用（DPI 变化、设备丢失后重建）；内部先释放旧位图。
    bool CreateDeviceResources(ID2D1RenderTarget* target, HINSTANCE instance, UINT dpi);

    // 丢弃设备相关资源（只释放图标位图，路径与文字格式保留）。
    void DiscardDeviceResources();

    // 标题栏高度（DIP）。取写死常量，与 DPI 无关。
    float Height() const
    {
        return kHeight;
    }

    // 在客户区坐标系（DIP）绘制标题栏，左上角 (0,0)，宽度 width。
    // active 为 false 时整条（文字+图标+按钮）用失焦灰，且不画 hover/pressed 底板（#0409）。
    // hovered / pressed 由调用方持有（WindowState），本类只负责按状态绘制。
    void Draw(ID2D1RenderTarget* target, float width, bool active, bool maximized,
              NopeViewTheme::AppTheme theme, Button hovered, Button pressed);

    // 命中测试（坐标与 width 均为 DIP）：按钮返回对应枚举，非按钮返回 None。
    Button HitTest(float x, float y, float width) const;
    // 是否落在标题栏（不含按钮）区域——供拖动/双击使用（DIP 坐标）。
    bool IsInTitleBar(float x, float y, float width) const;

private:
    struct ButtonRect
    {
        float m_left = 0.0f;
        float m_top = 0.0f;
        float m_right = 0.0f;
        float m_bottom = 0.0f;
    };

    ButtonRect GetButtonRect(int index, float width) const;
    void DrawButton(ID2D1RenderTarget* target, ID2D1Brush* brush,
                    const ButtonRect& rect, ID2D1PathGeometry* geometry) const;
    static Button ButtonAt(int index);
    static int IndexOf(Button button);

    IDWriteFactory* m_dwriteFactory = nullptr;
    IDWriteTextFormat* m_textFormat = nullptr;
    ID2D1PathGeometry* m_minimizePath = nullptr;
    ID2D1PathGeometry* m_maximizePath = nullptr;
    ID2D1PathGeometry* m_restorePath = nullptr;
    ID2D1PathGeometry* m_closePath = nullptr;
    ID2D1Bitmap* m_iconBitmap = nullptr;

    float m_textWidth = 0.0f;
};

}  // namespace NopeView
