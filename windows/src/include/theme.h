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

}  // namespace NopeViewTheme
