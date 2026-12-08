// ③-2：自绘标题栏。负责标题栏的布局、矢量图标、文字与命中测试。
// 绘制全部落在客户区顶部的一条内，窗口边框/圆角/阴影仍由系统负责。
// hover/pressed 状态反馈、双击、失焦首次点击等交互细节留到 ③-3。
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

    TitleBar() = default;
    ~TitleBar();

    TitleBar(const TitleBar&) = delete;
    TitleBar& operator=(const TitleBar&) = delete;

    // 创建设备无关资源（DirectWrite 工厂/文字格式、D2D path geometry）与图标位图。
    // factory / target 必须已创建；instance 用于从 ico 资源取 16×16 图标。
    bool Initialize(ID2D1Factory* factory, ID2D1RenderTarget* target, HINSTANCE instance);

    // 标题栏高度（像素）。取系统按钮高度与标题文字高度的较大者。
    float Height() const
    {
        return m_height;
    }

    // 在客户区坐标系绘制标题栏，左上角 (0,0)，宽度 width。
    // active 为 false 时整条（文字+图标+按钮）用失焦灰，且不画 hover/pressed 底板（#0409）。
    // hovered / pressed 由调用方持有（WindowState），本类只负责按状态绘制。
    void Draw(ID2D1RenderTarget* target, float width, bool active, bool maximized,
              NopeViewTheme::AppTheme theme, Button hovered, Button pressed);

    // 命中测试：按钮返回对应枚举，非按钮返回 None。
    Button HitTest(float x, float y, float width) const;
    // 是否落在标题栏（不含按钮）区域——供拖动/双击使用。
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

    float m_height = 0.0f;
    float m_buttonWidth = 0.0f;
    float m_textWidth = 0.0f;
};

}  // namespace NopeView
