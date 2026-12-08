// ③-4：DPI 换算工具。DIP（设备无关像素）是布局单位，物理像素是绘制/命中单位。
// 倍数 = 窗口 DPI / 96：100%→1.0、125%→1.25、150%→1.5、175%→1.75、200%→2.0。
#pragma once

#include <windows.h>

namespace NopeView::Dpi
{
constexpr float kBaseDpi = 96.0f;

inline float ScaleForDpi(UINT dpi)
{
    return static_cast<float>(dpi) / kBaseDpi;
}

// 物理像素 → DIP。鼠标消息、窗口矩形全是物理像素，喂给标题栏命中测试前必须换算。
inline float PixelsToDips(int pixels, UINT dpi)
{
    return static_cast<float>(pixels) / ScaleForDpi(dpi);
}

// DIP → 物理像素，四舍五入。
inline int DipsToPixels(float dips, UINT dpi)
{
    return static_cast<int>(dips * ScaleForDpi(dpi) + 0.5f);
}
}  // namespace NopeView::Dpi
