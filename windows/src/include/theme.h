// Fluent 2 设计令牌的 C++ constexpr 转写（#0617）。
// 色值来源：@fluentui/tokens@1.0.0-alpha.24 官方包，逐项抄录，不臆造。
// alias/lightColor.cjs 与 alias/darkColor.cjs 给出令牌到 global/colors.cjs 色阶的映射，
// 本文件把用到的色阶转成 D2D1_COLOR_F（r/g/b/a 顺序）。
#pragma once

#include <d2d1.h>

namespace NopeViewTheme
{

enum class AppTheme
{
    Light,
    Dark,
};

// colorNeutralBackground1：浅色 = white #FFFFFF，深色 = grey[16] #292929。
constexpr D2D1_COLOR_F kBackgroundLight = {1.0f, 1.0f, 1.0f, 1.0f};
constexpr D2D1_COLOR_F kBackgroundDark = {41.0f / 255.0f, 41.0f / 255.0f, 41.0f / 255.0f, 1.0f};

// colorNeutralForeground1：浅色 = grey[14] #242424，深色 = white #FFFFFF。
constexpr D2D1_COLOR_F kForegroundLight = {36.0f / 255.0f, 36.0f / 255.0f, 36.0f / 255.0f, 1.0f};
constexpr D2D1_COLOR_F kForegroundDark = {1.0f, 1.0f, 1.0f, 1.0f};

// colorNeutralForegroundDisabled：浅色 = grey[74] #BDBDBD，深色 = grey[36] #5C5C5C。
constexpr D2D1_COLOR_F kDisabledLight = {189.0f / 255.0f, 189.0f / 255.0f, 189.0f / 255.0f, 1.0f};
constexpr D2D1_COLOR_F kDisabledDark = {92.0f / 255.0f, 92.0f / 255.0f, 92.0f / 255.0f, 1.0f};

// ③-3：透明底按钮的交互底板（#0418 只变底板不变图标）。
// colorSubtleBackgroundHover：浅色 = grey[96] #F5F5F5，深色 = grey[22] #383838。
constexpr D2D1_COLOR_F kHoverLight = {245.0f / 255.0f, 245.0f / 255.0f, 245.0f / 255.0f, 1.0f};
constexpr D2D1_COLOR_F kHoverDark = {56.0f / 255.0f, 56.0f / 255.0f, 56.0f / 255.0f, 1.0f};

// colorSubtleBackgroundPressed：浅色 = grey[88] #E0E0E0，深色 = grey[18] #2E2E2E。
constexpr D2D1_COLOR_F kPressedLight = {224.0f / 255.0f, 224.0f / 255.0f, 224.0f / 255.0f, 1.0f};
constexpr D2D1_COLOR_F kPressedDark = {46.0f / 255.0f, 46.0f / 255.0f, 46.0f / 255.0f, 1.0f};

// ③-3：关闭按钮的红色沿用系统惯例（#0366 是 #0418 的完整例外，红底配白叉）。
// 实测值：200% 缩放下采样控制面板窗口的关闭键——hover R196,G43,B28 = #C42B1C，
// pressed R178,G42,B27 = #B22A1B。两个主题共用同一组红。
constexpr D2D1_COLOR_F kCloseHover = {196.0f / 255.0f, 43.0f / 255.0f, 28.0f / 255.0f, 1.0f};
constexpr D2D1_COLOR_F kClosePressed = {178.0f / 255.0f, 42.0f / 255.0f, 27.0f / 255.0f, 1.0f};
constexpr D2D1_COLOR_F kCloseGlyph = {1.0f, 1.0f, 1.0f, 1.0f};

inline const D2D1_COLOR_F& Background(AppTheme theme)
{
    return theme == AppTheme::Dark ? kBackgroundDark : kBackgroundLight;
}

inline const D2D1_COLOR_F& Foreground(AppTheme theme)
{
    return theme == AppTheme::Dark ? kForegroundDark : kForegroundLight;
}

inline const D2D1_COLOR_F& DisabledForeground(AppTheme theme)
{
    return theme == AppTheme::Dark ? kDisabledDark : kDisabledLight;
}

inline const D2D1_COLOR_F& HoverBackground(AppTheme theme)
{
    return theme == AppTheme::Dark ? kHoverDark : kHoverLight;
}

inline const D2D1_COLOR_F& PressedBackground(AppTheme theme)
{
    return theme == AppTheme::Dark ? kPressedDark : kPressedLight;
}

}  // namespace NopeViewTheme
