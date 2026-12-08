// 进程入口、消息循环、窗口骨架与 D2D 渲染底座（②-1～②-4、③-1、③-2）。
// ②-3：首次显示策略——隐藏创建、主屏最大化、还原态 60% 工作区居中、
// 位置失效拉回。settings.json 读写在 ④-1/④-2，本阶段状态从内存默认值取。
// ②-4：多实例与退出流程——统一 AppUserModelID 合并任务栏图标、窗口标题带
// 序号区分预览、PostQuitMessage 干净退出、WM_QUERYENDSESSION 留标记。
// ③-1：D2D 渲染底座——COM 初始化、多线程工厂、HWND 渲染目标、客户区背景
// 跟随系统深浅主题（Fluent 2 令牌），中央与右下角保持空白。
// ③-2：自绘标题栏——WM_NCCALCSIZE 去掉系统标题栏、DirectWrite 文字、
// D2D path 矢量按钮图标、基本点击与拖动；系统边框/圆角/阴影保留。
// ③-4：DPI 与设备丢失——渲染目标按窗口真实 DPI 出图（DIP 布局），消息入口把
// 物理像素换算成 DIP，响应 WM_DPICHANGED，并在画布作废时重建资源。
// ④-1：settings.json 读写框架——启动时定位/探测/读底稿，window 显示后首次生成，
// 关闭与关机时原子写盘。只写不读：恢复逻辑在 ④-2。
#include <cstdlib>
#include <cwchar>
#include <string>
#include <windows.h>
#include <windowsx.h>
#include <d2d1.h>
#include <shobjidl.h>

#include "dpi.h"
#include "settings.h"
#include "theme.h"
#include "titlebar.h"

namespace
{
using NopeViewTheme::AppTheme;
// ③-4：换算工具在 NopeView::Dpi 里，这里起个别名，避免每处都写全名。
namespace Dpi = NopeView::Dpi;

constexpr const wchar_t kClassName[] = L"NopeView";
// #0441：所有实例共用同一 AppUserModelID，任务栏合并为一个图标。
constexpr const wchar_t kAppUserModelId[] = L"NopeView";
// ③-4：最小窗口尺寸是 DIP（逻辑尺寸），WM_GETMINMAXINFO 里再乘缩放换成像素。
constexpr int kMinLandscapeWidth = 640;
constexpr int kMinLandscapeHeight = 360;
constexpr int kRestorePercent = 60;
// 临时测试注入开关（④-2 接上配置后移除）：restore / invalid。
constexpr const wchar_t kTestStateVar[] = L"NOPEVIEW_TEST_STATE";
// 临时序号注入（④-2 接上 settings.json 后移除）：模拟"读出下一序号"。
// 窗口标题据此显示 NopeView N，验证任务栏预览序号逻辑。
constexpr const wchar_t kTestNextIdVar[] = L"NOPEVIEW_TEST_NEXT_ID";
constexpr int kDefaultNextId = 1;
// 临时主题注入（④-2 接上配置后移除）：light / dark 覆盖系统主题。
constexpr const wchar_t kTestThemeVar[] = L"NOPEVIEW_TEST_THEME";
// ③-4 设备丢失注入：第 N 次绘制成功后主动作废画布，验证"丢失 → 重建"路径。
constexpr const wchar_t kTestDropTargetVar[] = L"NOPEVIEW_TEST_DROP_TARGET";
// ③-4 DPI 注入：WM_DPICHANGED 是 sync-only 消息且 lParam 是指针，跨进程发不进来，
// 由这两条自定义消息在进程内转发：+1 只换 DPI（跳过窗口调整），+2 连建议矩形一起给
//（按新旧 DPI 比例缩放当前窗口，等价于拖到另一块屏）。④ 前移除。
constexpr UINT kTestSetDpiMessage = WM_APP + 1;
constexpr UINT kTestSetDpiMessageWithRect = WM_APP + 2;

enum class TestMode
{
    None,
    Restore,
    Invalid,
};

// ③-1：COM 初始化 RAII。D2D 是 COM 组件，UI 线程用单线程套间（STA）。
class ComInitializer
{
public:
    ComInitializer() : m_initialized(SUCCEEDED(::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
    {
    }
    ~ComInitializer()
    {
        if (m_initialized)
        {
            ::CoUninitialize();
        }
    }
    bool IsInitialized() const
    {
        return m_initialized;
    }
    ComInitializer(const ComInitializer&) = delete;
    ComInitializer& operator=(const ComInitializer&) = delete;

private:
    bool m_initialized;
};

// #0132：D2D 多线程工厂，整个进程一份。
ID2D1Factory* GetD2DFactory()
{
    static ID2D1Factory* factory = nullptr;
    static bool attempted = false;
    if (!attempted)
    {
        attempted = true;
        (void)::D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, &factory);
    }
    return factory;
}

// 读系统深浅主题：临时注入优先，其次注册表 AppsUseLightTheme（缺省浅色）。
NopeViewTheme::AppTheme ReadSystemTheme()
{
    wchar_t value[16] = {};
    const DWORD length = ::GetEnvironmentVariableW(kTestThemeVar, value, 16);
    if (length > 0 && length < 16)
    {
        if (::wcscmp(value, L"dark") == 0)
        {
            return AppTheme::Dark;
        }
        if (::wcscmp(value, L"light") == 0)
        {
            return AppTheme::Light;
        }
    }

    HKEY key = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        0, KEY_READ, &key) != ERROR_SUCCESS)
    {
        return AppTheme::Light;
    }
    DWORD appsUseLightTheme = 1;
    DWORD size = sizeof(appsUseLightTheme);
    const LSTATUS result = ::RegQueryValueExW(key, L"AppsUseLightTheme", nullptr, nullptr,
                                              reinterpret_cast<BYTE*>(&appsUseLightTheme), &size);
    (void)::RegCloseKey(key);
    if (result != ERROR_SUCCESS)
    {
        return AppTheme::Light;
    }
    return appsUseLightTheme != 0 ? AppTheme::Light : AppTheme::Dark;
}

struct MonitorLayout
{
    RECT m_target{};
    RECT m_primaryWork{};
    bool m_hasPrimary = false;
    bool m_targetVisible = false;
};

BOOL CALLBACK ScanMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM param)
{
    auto* layout = reinterpret_cast<MonitorLayout*>(param);
    MONITORINFO monitorInfo{};
    monitorInfo.cbSize = sizeof(monitorInfo);
    if (::GetMonitorInfoW(monitor, &monitorInfo) == FALSE)
    {
        return TRUE;
    }
    // 第一个显示器作兜底；若遇到主显示器则覆盖。
    if (!layout->m_hasPrimary)
    {
        layout->m_primaryWork = monitorInfo.rcWork;
        layout->m_hasPrimary = true;
    }
    if ((monitorInfo.dwFlags & MONITORINFOF_PRIMARY) != 0)
    {
        layout->m_primaryWork = monitorInfo.rcWork;
        layout->m_hasPrimary = true;
    }
    RECT intersection{};
    if (::IntersectRect(&intersection, &layout->m_target, &monitorInfo.rcWork) != FALSE)
    {
        layout->m_targetVisible = true;
    }
    return TRUE;
}

MonitorLayout ScanMonitors(const RECT& target)
{
    MonitorLayout layout{};
    layout.m_target = target;
    ::EnumDisplayMonitors(nullptr, nullptr, ScanMonitor, reinterpret_cast<LPARAM>(&layout));
    return layout;
}

RECT ComputeCenteredRect(const RECT& workArea)
{
    const int workWidth = workArea.right - workArea.left;
    const int workHeight = workArea.bottom - workArea.top;
    int width = workWidth * kRestorePercent / 100;
    int height = workHeight * kRestorePercent / 100;
    if (width < kMinLandscapeWidth)
    {
        width = kMinLandscapeWidth;
    }
    if (height < kMinLandscapeHeight)
    {
        height = kMinLandscapeHeight;
    }
    const int x = workArea.left + (workWidth - width) / 2;
    const int y = workArea.top + (workHeight - height) / 2;
    return RECT{x, y, x + width, y + height};
}

// 临时序号注入（④-2 接上 settings.json 后移除）：读出"下一个序号"。
// 缺省从 1 开始（#0493 序号缺省 1），非法值（<=0 / 非数字）也按 1 处理。
int ReadNextInstanceId()
{
    wchar_t value[32] = {};
    const DWORD length = ::GetEnvironmentVariableW(kTestNextIdVar, value, 32);
    if (length == 0 || length >= 32)
    {
        return kDefaultNextId;
    }
    wchar_t* end = nullptr;
    const long parsed = ::wcstol(value, &end, 10);
    if (end == value || *end != L'\0' || parsed < 1 || parsed > 9999)
    {
        return kDefaultNextId;
    }
    return static_cast<int>(parsed);
}

std::wstring MakeWindowTitle(int instanceId)
{
    return std::wstring(kClassName) + L" " + std::to_wstring(instanceId);
}

TestMode ReadTestMode()
{
    wchar_t value[64] = {};
    const DWORD length = ::GetEnvironmentVariableW(kTestStateVar, value, 64);
    if (length == 0 || length >= 64)
    {
        return TestMode::None;
    }
    if (::wcscmp(value, L"restore") == 0)
    {
        return TestMode::Restore;
    }
    if (::wcscmp(value, L"invalid") == 0)
    {
        return TestMode::Invalid;
    }
    return TestMode::None;
}

// ③-4：读取设备丢失注入帧号（缺省 0 = 不注入）。第 N 次绘制后主动作废画布。
int ReadDropTargetFrames()
{
    wchar_t value[16] = {};
    const DWORD length = ::GetEnvironmentVariableW(kTestDropTargetVar, value, 16);
    if (length == 0 || length >= 16)
    {
        return 0;
    }
    wchar_t* end = nullptr;
    const long parsed = ::wcstol(value, &end, 10);
    if (end == value || *end != L'\0' || parsed <= 0 || parsed > 1000)
    {
        return 0;
    }
    return static_cast<int>(parsed);
}

struct WindowState
{
    HWND m_hwnd = nullptr;
    RECT m_windowRect{};
    RECT m_restoreRect{};
    bool m_maximized = false;
    // ③-1：每窗口一份 HWND 渲染目标与当前主题。
    ID2D1HwndRenderTarget* m_renderTarget = nullptr;
    AppTheme m_theme = AppTheme::Light;
    // ③-2：自绘标题栏；m_active 决定整条是否变灰；m_pressedButton 记录按下态。
    NopeView::TitleBar m_titleBar;
    bool m_active = true;
    NopeView::TitleBar::Button m_pressedButton = NopeView::TitleBar::Button::None;
    // ③-3：鼠标当前悬停的按钮；失焦后首次点击要吞掉的那一次按下（#0408）。
    NopeView::TitleBar::Button m_hoverButton = NopeView::TitleBar::Button::None;
    bool m_swallowNextDown = false;
    // 是否已向系统注册鼠标离开通知（TrackMouseEvent 只管一次）。
    bool m_trackingClientLeave = false;
    bool m_trackingNonClientLeave = false;
    // ③-4：窗口 DPI。只认 WM_DPICHANGED 的 wParam——注入消息时窗口没真移动，
    // GetDpiForWindow 仍返回旧值，拿它读会测不出问题。
    UINT m_dpi = 96;
    // 画布失效标记：EndDraw/Resize 报 D2DERR_RECREATE_TARGET 或 DPI 变化时置位，
    // 下一次 WM_PAINT 统一重建（决策 8）。
    bool m_targetLost = false;
    // 设备丢失注入（NOPEVIEW_TEST_DROP_TARGET）与当前绘制帧计数，④ 前移除。
    int m_dropAfterFrames = 0;
    int m_paintCount = 0;
    // ④-1：配置存取器（生命周期在 wWinMain，窗口只借指针）与本次实例序号。
    NopeView::Settings::Store* m_settings = nullptr;
    int m_nextInstanceId = 1;
};

WindowState* GetState(HWND hwnd)
{
    return reinterpret_cast<WindowState*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

// ③-4b：客户区宽度（物理像素）。标题栏布局与命中测试全部在像素空间进行，
// 与鼠标消息、GetClientRect 同量纲，入口不再做 DIP 换算。
int ClientWidthPixels(HWND hwnd)
{
    RECT client{};
    ::GetClientRect(hwnd, &client);
    return client.right - client.left;
}

// ③-4：丢弃画布与设备相关资源（标题栏图标位图）。路径与文字格式是设备无关的，保留。
void DiscardRenderTarget(WindowState* state)
{
    if (state == nullptr)
    {
        return;
    }
    state->m_titleBar.DiscardDeviceResources();
    if (state->m_renderTarget != nullptr)
    {
        state->m_renderTarget->Release();
        state->m_renderTarget = nullptr;
    }
}

// ③-4：创建/重建画布与设备相关资源。首次创建、DPI 变化、设备丢失共用这一条路径；
// 渲染目标的 DPI 取 state->m_dpi，使 D2D 逻辑单位等于 DIP。
bool CreateDeviceResources(WindowState* state, HWND hwnd)
{
    if (state == nullptr)
    {
        return false;
    }
    DiscardRenderTarget(state);

    RECT client{};
    ::GetClientRect(hwnd, &client);
    const D2D1_SIZE_U pixelSize{static_cast<UINT32>(client.right - client.left),
                                static_cast<UINT32>(client.bottom - client.top)};
    ID2D1Factory* factory = GetD2DFactory();
    if (factory == nullptr || pixelSize.width == 0 || pixelSize.height == 0)
    {
        return false;
    }

    const float dpi = static_cast<float>(state->m_dpi);
    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), dpi, dpi);
    if (FAILED(factory->CreateHwndRenderTarget(
            props, D2D1::HwndRenderTargetProperties(hwnd, pixelSize), &state->m_renderTarget)))
    {
        state->m_renderTarget = nullptr;
        return false;
    }

    const HINSTANCE instance =
        reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));
    // 图标重建失败不致命：按钮与文字仍能画，只是左上角缺图标。
    (void)state->m_titleBar.CreateDeviceResources(state->m_renderTarget, instance, state->m_dpi);
    return true;
}

// ③-3：标题栏条带判定（含按钮区与空白区），坐标为物理像素。
// ③-4d：条带范围不再另写一份，统一由 TitleBar::HitTest 回答。
bool IsInTitleBarBand(HWND hwnd, const WindowState& state, int x, int y)
{
    return state.m_titleBar.HitTest(x, y, ClientWidthPixels(hwnd)).m_inBand;
}

// ③-3：hover 状态收口。WM_MOUSEMOVE（客户区坐标）与 WM_NCMOUSEMOVE（屏幕坐标经
// ScreenToClient 转换）都走这里——标题栏空白区属非客户区、按钮区属客户区，两套
// 消息各判一次会让状态不一致（比如从按钮滑到空白处 hover 卡住不消失）。
// ③-4b：x / y 直接用物理像素，与标题栏的整数像素边界同量纲。
void UpdateHover(HWND hwnd, WindowState* state, int x, int y)
{
    if (state == nullptr)
    {
        return;
    }
    const int width = ClientWidthPixels(hwnd);

    // #0414：按下期间一旦移出按钮就取消按下态，之后不给任何反馈；
    // 移回来只恢复悬停（hover），不恢复按下态，必须重新按下才算数。
    if (state->m_pressedButton != NopeView::TitleBar::Button::None)
    {
        if (state->m_titleBar.HitTest(x, y, width).m_button != state->m_pressedButton)
        {
            state->m_pressedButton = NopeView::TitleBar::Button::None;
            state->m_hoverButton = NopeView::TitleBar::Button::None;
            ::InvalidateRect(hwnd, nullptr, FALSE);
        }
        return;
    }

    // #0409：失焦窗口不给 hover 反馈。
    const NopeView::TitleBar::Button hovered =
        state->m_active ? state->m_titleBar.HitTest(x, y, width).m_button
                        : NopeView::TitleBar::Button::None;
    if (state->m_hoverButton != hovered)
    {
        state->m_hoverButton = hovered;
        ::InvalidateRect(hwnd, nullptr, FALSE);
    }
}

// 清除悬停与按下态（鼠标离开窗口、窗口失焦时用）。
void ClearPointerState(HWND hwnd, WindowState* state)
{
    if (state == nullptr)
    {
        return;
    }
    if (state->m_hoverButton != NopeView::TitleBar::Button::None ||
        state->m_pressedButton != NopeView::TitleBar::Button::None)
    {
        state->m_hoverButton = NopeView::TitleBar::Button::None;
        state->m_pressedButton = NopeView::TitleBar::Button::None;
        ::InvalidateRect(hwnd, nullptr, FALSE);
    }
}

// ③-4c：把 WindowState 里的视觉字段打包给绘制器，绘制入参不再散成七个。
NopeView::TitleBar::VisualState MakeVisualState(const WindowState& state)
{
    NopeView::TitleBar::VisualState visual;
    visual.m_active = state.m_active;
    visual.m_maximized = state.m_maximized;
    visual.m_theme = state.m_theme;
    visual.m_hovered = state.m_hoverButton;
    visual.m_pressed = state.m_pressedButton;
    return visual;
}

// ④-1：把窗口状态交给配置层写盘。关闭（#0425）与关机（#0479）两条路径共用；
// 写不进去是配置层自己的事（静默，见 #0475），这里不处理返回值。
void SaveSettings(NopeView::Settings::Store* store, const WindowState& state)
{
    if (store == nullptr)
    {
        return;
    }
    NopeView::Settings::Placement placement;
    placement.m_restoreRect = state.m_restoreRect;
    placement.m_maximized = state.m_maximized;
    placement.m_nextInstanceId = state.m_nextInstanceId;
    store->Write(placement);
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
    case WM_CREATE:
    {
        auto* state = new WindowState{};
        state->m_hwnd = hwnd;
        // ④-1：配置层由 wWinMain 持有，经 CreateWindowExW 的 lpCreateParams 传进来。
        state->m_settings = static_cast<NopeView::Settings::Store*>(
            reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        ::GetWindowRect(hwnd, &state->m_windowRect);
        state->m_restoreRect = state->m_windowRect;
        state->m_theme = ReadSystemTheme();
        // ③-4：创建时窗口已绑定到目标显示器，此刻读 DPI 是准的；之后只认 WM_DPICHANGED。
        state->m_dpi = ::GetDpiForWindow(hwnd);
        state->m_dropAfterFrames = ReadDropTargetFrames();
        // 先绑定状态：下面的 SetWindowPos 会同步重入 WM_NCCALCSIZE / WM_SIZE，
        // 重入时 GetState 必须已经能拿到对象。
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        // ③-2：创建期强制触发一次 WM_NCCALCSIZE。MSDN《Custom Window Frame Using
        // DWM》明确要求：处理 WM_NCCALCSIZE 的结果在客户区被 resize 之前不可见，
        // 初始视图仍会显示系统标题栏，必须用 SetWindowPos + SWP_FRAMECHANGED 触发。
        ::SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                       SWP_FRAMECHANGED | SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        // ③-4：设备无关资源（path/文字格式）只建一次；画布按窗口真实 DPI 创建，
        // D2D 逻辑单位从此等于 DIP（100% 下 1:1，200% 下 1 DIP = 2 像素）。
        ID2D1Factory* factory = GetD2DFactory();
        if (factory != nullptr)
        {
            (void)state->m_titleBar.InitializeDeviceIndependent(factory);
        }
        (void)CreateDeviceResources(state, hwnd);
        return 0;
    }
    case WM_GETMINMAXINFO:
    {
        // ③-4：最小尺寸按 DIP 定义，换算成物理像素再告诉系统。WM_GETMINMAXINFO 早于
        // WM_CREATE，此时 state 可能还不存在，用 GetDpiForWindow 兜底。
        auto* minMaxInfo = reinterpret_cast<MINMAXINFO*>(lParam);
        auto* state = GetState(hwnd);
        const UINT dpi = state != nullptr ? state->m_dpi : ::GetDpiForWindow(hwnd);
        const int minW = Dpi::DipsToPixels(static_cast<float>(kMinLandscapeWidth), dpi);
        const int minH = Dpi::DipsToPixels(static_cast<float>(kMinLandscapeHeight), dpi);
        RECT windowRect{};
        ::GetWindowRect(hwnd, &windowRect);
        const int windowWidth = windowRect.right - windowRect.left;
        const int windowHeight = windowRect.bottom - windowRect.top;
        if (windowWidth >= windowHeight)
        {
            minMaxInfo->ptMinTrackSize.x = minW;
            minMaxInfo->ptMinTrackSize.y = minH;
        }
        else
        {
            minMaxInfo->ptMinTrackSize.x = minH;
            minMaxInfo->ptMinTrackSize.y = minW;
        }
        return 0;
    }
    case WM_NCCALCSIZE:
        // ③-2：自绘标题栏——让客户区覆盖整个窗口（含系统标题栏位置），
        // 系统边框、圆角、阴影仍交给 DWM 绘制。
        // 依据 MSDN：wParam==TRUE 时不处理 rgrc 数组、直接返回 0，客户区即被
        // 调整为窗口大小，框架与标题项被移除。
        // 注意 rgrc[0] 传入时表示"提议的新窗口矩形"，函数返回后才表示新客户区；
        // rgrc[2] 是改动前的旧客户区，不能拿来当窗口矩形用。
        if (wParam == TRUE)
        {
            // 最大化时窗口矩形会向屏幕外扩展一个"隐藏边框"宽度，若客户区照抄窗口
            // 矩形，就会每边多出约 13px：标题栏顶部被屏幕边缘切掉、底部压在任务栏
            // 下方。这里把客户区收回工作区，还原正常的最大化观感。
            if (::IsZoomed(hwnd) != FALSE)
            {
                auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
                const UINT dpi = ::GetDpiForWindow(hwnd);
                const int frameX = ::GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) +
                                   ::GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                const int frameY = ::GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) +
                                   ::GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                params->rgrc[0].left += frameX;
                params->rgrc[0].top += frameY;
                params->rgrc[0].right -= frameX;
                params->rgrc[0].bottom -= frameY;
            }
            return 0;
        }
        break;
    case WM_NCHITTEST:
    {
        // ③-2：客户区已覆盖整个窗口，系统不再为非客户区提供命中结果，
        // 这里自行判定。优先级：边框缩放 > 标题栏按钮 > 标题栏拖动 > 客户区。
        const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        RECT window{};
        ::GetWindowRect(hwnd, &window);
        // ③-4：边框命中厚度必须等于 DWM 实际画出的边框，按窗口 DPI 取。
        // 这个值不是 DIP 恒定的（100% 8px、200% 13px），不能写死成 DIP。
        auto* state = GetState(hwnd);
        const UINT dpi = state != nullptr ? state->m_dpi : ::GetDpiForWindow(hwnd);
        const int borderX = static_cast<int>(::GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi)) +
                            static_cast<int>(::GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi));
        const int borderY = static_cast<int>(::GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi)) +
                            static_cast<int>(::GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi));
        const bool atLeft = point.x < window.left + borderX;
        const bool atRight = point.x >= window.right - borderX;
        const bool atTop = point.y < window.top + borderY;
        const bool atBottom = point.y >= window.bottom - borderY;
        if (atTop && atLeft)
        {
            return HTTOPLEFT;
        }
        if (atTop && atRight)
        {
            return HTTOPRIGHT;
        }
        if (atBottom && atLeft)
        {
            return HTBOTTOMLEFT;
        }
        if (atBottom && atRight)
        {
            return HTBOTTOMRIGHT;
        }
        if (atLeft)
        {
            return HTLEFT;
        }
        if (atRight)
        {
            return HTRIGHT;
        }
        if (atTop)
        {
            return HTTOP;
        }
        if (atBottom)
        {
            return HTBOTTOM;
        }

        if (state != nullptr)
        {
            POINT client{point.x, point.y};
            if (::ScreenToClient(hwnd, &client) != FALSE)
            {
                // ③-4b：鼠标坐标本身就是物理像素，直接与标题栏的整数像素边界比较。
                const int clientX = client.x;
                const int clientY = client.y;
                const int width = ClientWidthPixels(hwnd);
                // ③-4d：一次布局算出完整结论——按钮区 / 标题栏空白区 / 客户区。
                const NopeView::TitleBar::HitResult hit =
                    state->m_titleBar.HitTest(clientX, clientY, width);
                // 按钮区域留给本窗口自己处理点击；标题栏其余部分交系统拖动/双击最大化。
                if (hit.m_button != NopeView::TitleBar::Button::None)
                {
                    return HTCLIENT;
                }
                if (hit.InCaption())
                {
                    return HTCAPTION;
                }
            }
        }
        return HTCLIENT;
    }
    case WM_ACTIVATE:
    {
        // ③-2：失焦整条变灰（#0448），切换时重绘。
        auto* state = GetState(hwnd);
        if (state != nullptr)
        {
            const bool active = LOWORD(wParam) != WA_INACTIVE;
            if (!active)
            {
                // ③-3：失焦后不再保留悬停/按下反馈（#0409），也清掉待吞的按下标志。
                state->m_hoverButton = NopeView::TitleBar::Button::None;
                state->m_pressedButton = NopeView::TitleBar::Button::None;
                state->m_swallowNextDown = false;
            }
            if (state->m_active != active)
            {
                state->m_active = active;
                ::InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        break;
    }
    case WM_MOUSEACTIVATE:
    {
        // #0408：窗口失焦时按在按钮上的那一下只用于激活窗口。
        // 消息顺序上 WM_ACTIVATE 先于 WM_LBUTTONDOWN 到达，等到按下分支再看
        // m_active 已经来不及（那时窗口已激活）；所以这里先记下"这一下要吞掉"，
        // 由下面的 WM_LBUTTONDOWN 分支执行吞掉动作。空白区不记，拖动不受影响。
        auto* state = GetState(hwnd);
        if (state != nullptr && !state->m_active && HIWORD(lParam) == WM_LBUTTONDOWN)
        {
            POINT point{};
            if (::GetCursorPos(&point) != FALSE && ::ScreenToClient(hwnd, &point) != FALSE &&
                state->m_titleBar.HitTest(point.x, point.y, ClientWidthPixels(hwnd)).m_button !=
                    NopeView::TitleBar::Button::None)
            {
                state->m_swallowNextDown = true;
            }
        }
        break;
    }
    case WM_LBUTTONDOWN:
    {
        auto* state = GetState(hwnd);
        if (state != nullptr)
        {
            if (state->m_swallowNextDown)
            {
                // #0408：失焦后的首次点击只把窗口带到前台，不作为按钮点击。
                state->m_swallowNextDown = false;
                return 0;
            }
            const int width = ClientWidthPixels(hwnd);
            const NopeView::TitleBar::Button button = state->m_titleBar.HitTest(
                GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), width).m_button;
            if (button != NopeView::TitleBar::Button::None)
            {
                // 先 SetCapture 再记按下态：SetCapture 可能同步触发 WM_CAPTURECHANGED，
                // 那个分支会清掉按下态，顺序反了会让本次按下立刻作废。
                ::SetCapture(hwnd);
                state->m_pressedButton = button;
                state->m_hoverButton = button;
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }
        break;
    }
    case WM_LBUTTONUP:
    {
        auto* state = GetState(hwnd);
        if (state != nullptr)
        {
            // 无论是否命中按钮，一次完整点击结束后都不应残留"待吞"标志。
            state->m_swallowNextDown = false;
        }
        if (state != nullptr && state->m_pressedButton != NopeView::TitleBar::Button::None)
        {
            // 先取走并清空按下态，再 ReleaseCapture：ReleaseCapture 会同步触发
            // WM_CAPTURECHANGED，若先释放再读，按下态已被那个分支清成 None。
            const NopeView::TitleBar::Button pressed = state->m_pressedButton;
            state->m_pressedButton = NopeView::TitleBar::Button::None;
            ::ReleaseCapture();
            const int width = ClientWidthPixels(hwnd);
            const NopeView::TitleBar::Button released = state->m_titleBar.HitTest(
                GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), width).m_button;
            state->m_hoverButton = released;
            ::InvalidateRect(hwnd, nullptr, FALSE);
            if (released == pressed)
            {
                switch (pressed)
                {
                case NopeView::TitleBar::Button::Minimize:
                    ::ShowWindow(hwnd, SW_MINIMIZE);
                    break;
                case NopeView::TitleBar::Button::Maximize:
                    ::ShowWindow(hwnd, ::IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
                    break;
                case NopeView::TitleBar::Button::Close:
                    ::SendMessageW(hwnd, WM_CLOSE, 0, 0);
                    break;
                default:
                    break;
                }
            }
            return 0;
        }
        break;
    }
    case WM_MOUSEMOVE:
    {
        auto* state = GetState(hwnd);
        if (state != nullptr)
        {
            if (!state->m_trackingClientLeave)
            {
                TRACKMOUSEEVENT track{};
                track.cbSize = sizeof(track);
                track.dwFlags = TME_LEAVE;
                track.hwndTrack = hwnd;
                if (::TrackMouseEvent(&track) != FALSE)
                {
                    state->m_trackingClientLeave = true;
                }
            }
            UpdateHover(hwnd, state, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        }
        break;
    }
    case WM_NCMOUSEMOVE:
    {
        // 标题栏空白区属非客户区，lParam 是屏幕坐标。
        auto* state = GetState(hwnd);
        if (state != nullptr)
        {
            if (!state->m_trackingNonClientLeave)
            {
                TRACKMOUSEEVENT track{};
                track.cbSize = sizeof(track);
                track.dwFlags = TME_LEAVE | TME_NONCLIENT;
                track.hwndTrack = hwnd;
                if (::TrackMouseEvent(&track) != FALSE)
                {
                    state->m_trackingNonClientLeave = true;
                }
            }
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (::ScreenToClient(hwnd, &point) != FALSE)
            {
                UpdateHover(hwnd, state, point.x, point.y);
            }
        }
        break;
    }
    case WM_MOUSELEAVE:
    {
        auto* state = GetState(hwnd);
        if (state != nullptr)
        {
            state->m_trackingClientLeave = false;
            ClearPointerState(hwnd, state);
        }
        break;
    }
    case WM_NCMOUSELEAVE:
    {
        auto* state = GetState(hwnd);
        if (state != nullptr)
        {
            state->m_trackingNonClientLeave = false;
            ClearPointerState(hwnd, state);
        }
        break;
    }
    case WM_NCLBUTTONDBLCLK:
        // #0403：忽略 Ctrl/Shift，双击一律最大化/还原。自己接管而不是交给
        // DefWindowProc，才能保证三条路径（纯双击、Ctrl+双击、Shift+双击）一致。
        ::ShowWindow(hwnd, ::IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
        return 0;
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MBUTTONDBLCLK:
    case WM_MOUSEWHEEL:
    {
        // #0391/#0392/#0405：标题栏内的右键、中键、滚轮一律无反应。
        auto* state = GetState(hwnd);
        if (state != nullptr)
        {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            // 滚轮的坐标是屏幕坐标，其余客户区消息是客户区坐标。
            const bool converted = (msg != WM_MOUSEWHEEL) || (::ScreenToClient(hwnd, &point) != FALSE);
            if (converted && IsInTitleBarBand(hwnd, *state, point.x, point.y))
            {
                return 0;
            }
        }
        break;
    }
    case WM_NCRBUTTONDOWN:
    case WM_NCRBUTTONUP:
    case WM_NCRBUTTONDBLCLK:
    case WM_NCMBUTTONDOWN:
    case WM_NCMBUTTONUP:
    case WM_NCMBUTTONDBLCLK:
    {
        // #0373：标题栏空白区的右键不得弹出系统菜单（DefWindowProc 默认会弹
        // "还原/移动/大小/关闭"）。非客户区消息的坐标是屏幕坐标。
        auto* state = GetState(hwnd);
        if (state != nullptr)
        {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (::ScreenToClient(hwnd, &point) != FALSE &&
                IsInTitleBarBand(hwnd, *state, point.x, point.y))
            {
                return 0;
            }
        }
        break;
    }
    case WM_CAPTURECHANGED:
    {
        // 鼠标在窗口外松开：取消按钮按下态。
        auto* state = GetState(hwnd);
        if (state != nullptr && state->m_pressedButton != NopeView::TitleBar::Button::None)
        {
            state->m_pressedButton = NopeView::TitleBar::Button::None;
            ::InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
    }
    case WM_SYSKEYDOWN:
        // #0480：屏蔽 Alt+Space 系统菜单。
        if (wParam == VK_SPACE)
        {
            return 0;
        }
        break;
    case WM_QUERYENDSESSION:
        // #0479：关机/注销时补写一次配置。写不进去也照常允许关机——
        // 为了一个配置文件拦住关机，代价远大于收益。
        if (auto* state = GetState(hwnd); state != nullptr)
        {
            SaveSettings(state->m_settings, *state);
        }
        return TRUE;
    case WM_DESTROY:
        // #0425：关闭按钮与 Alt+F4 都走 WM_CLOSE → 默认销毁 → WM_DESTROY，
        // 在此写盘并 PostQuitMessage 结束消息循环；状态对象在 WM_NCDESTROY 清理。
        if (auto* state = GetState(hwnd); state != nullptr)
        {
            SaveSettings(state->m_settings, *state);
        }
        ::PostQuitMessage(0);
        return 0;
    case kTestSetDpiMessage:
        // ③-4 测试注入：在进程内把"设 DPI"转成一次真正的 WM_DPICHANGED（lParam 传 0，
        // 跳过 SetWindowPos），用于在单屏上验证五档缩放。④ 前移除。
        if (wParam >= 96 && wParam <= 480)
        {
            ::SendMessageW(hwnd, WM_DPICHANGED,
                           static_cast<WPARAM>((wParam << 16) | (wParam & 0xFFFF)), 0);
        }
        return 0;
    case kTestSetDpiMessageWithRect:
        // ③-4 测试注入：连建议矩形一起给——按新旧 DPI 比例缩放当前窗口矩形，
        // 等价于真实跨屏时系统发来的建议矩形，用来验证 SetWindowPos 分支。④ 前移除。
        if (wParam >= 96 && wParam <= 480)
        {
            auto* testState = GetState(hwnd);
            RECT window{};
            ::GetWindowRect(hwnd, &window);
            const double ratio = static_cast<double>(wParam) /
                                 static_cast<double>(testState != nullptr && testState->m_dpi > 0
                                                         ? testState->m_dpi
                                                         : 96);
            const int newWidth = static_cast<int>((window.right - window.left) * ratio + 0.5);
            const int newHeight = static_cast<int>((window.bottom - window.top) * ratio + 0.5);
            RECT suggested{window.left, window.top, window.left + newWidth,
                           window.top + newHeight};
            ::SendMessageW(hwnd, WM_DPICHANGED,
                           static_cast<WPARAM>((wParam << 16) | (wParam & 0xFFFF)),
                           reinterpret_cast<LPARAM>(&suggested));
        }
        return 0;
    case WM_DPICHANGED:
    {
        // ③-4：窗口被拖到不同缩放的显示器（或系统缩放改变）。DPI 只认消息参数——
        // 注入消息时窗口并未真移动，GetDpiForWindow 仍返回旧值，拿它读会查不出问题。
        auto* state = GetState(hwnd);
        if (state == nullptr)
        {
            break;
        }
        const UINT newDpi = HIWORD(wParam);
        if (newDpi != 0)
        {
            state->m_dpi = newDpi;
        }
        // 最大化时系统建议矩形无意义，交给系统自己重排；还原态照建议矩形走（决策 3），
        // 保证窗口在新屏上"看起来一样大"。
        if (::IsZoomed(hwnd) == FALSE)
        {
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested != nullptr)
            {
                ::SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                               suggested->right - suggested->left,
                               suggested->bottom - suggested->top,
                               SWP_NOZORDER | SWP_NOACTIVATE);
                state->m_restoreRect = *suggested;
            }
        }
        // 画布 DPI 变了：下一帧统一重建（决策 8），不在这里直接换画布。
        state->m_targetLost = true;
        ::InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_SIZE:
    {
        auto* state = GetState(hwnd);
        if (state != nullptr)
        {
            if (wParam == SIZE_MAXIMIZED)
            {
                state->m_maximized = true;
            }
            else if (wParam == SIZE_RESTORED)
            {
                state->m_maximized = false;
                ::GetWindowRect(hwnd, &state->m_restoreRect);
            }
            // SIZE_MINIMIZED：不作为要记住的状态，m_maximized / m_restoreRect 不动。
            // ③-1：渲染目标跟随客户区尺寸变化（含最大化/还原/拖边缘）。
            // ③-4：Resize 也可能报 D2DERR_RECREATE_TARGET，同样走"标记 → 下帧重建"。
            if (state->m_renderTarget != nullptr && wParam != SIZE_MINIMIZED)
            {
                const D2D1_SIZE_U pixelSize{static_cast<UINT32>(LOWORD(lParam)),
                                            static_cast<UINT32>(HIWORD(lParam))};
                if (pixelSize.width > 0 && pixelSize.height > 0)
                {
                    if (state->m_renderTarget->Resize(pixelSize) == D2DERR_RECREATE_TARGET)
                    {
                        state->m_targetLost = true;
                        DiscardRenderTarget(state);
                    }
                }
                // 客户区覆盖整个窗口后，系统不会自动失效旧内容：不主动重绘就会
                // 停留在上一帧（最大化↔还原、拖边缘缩放时按钮会画到窗口外）。
                ::InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        break;
    }
    case WM_PAINT:
    {
        // ③-1：只清成主题背景色，中央与右下角不画任何元素（#0430/#0431）。
        PAINTSTRUCT paint{};
        ::BeginPaint(hwnd, &paint);
        auto* state = GetState(hwnd);
        if (state != nullptr)
        {
            // ③-4：设备丢失或 DPI 变化后，统一在绘制入口重建（决策 8）。
            if (state->m_targetLost || state->m_renderTarget == nullptr)
            {
                state->m_targetLost = false;
                (void)CreateDeviceResources(state, hwnd);
            }
            if (state->m_renderTarget != nullptr)
            {
                state->m_renderTarget->BeginDraw();
                state->m_renderTarget->Clear(NopeViewTheme::Background(state->m_theme));
                // ③-2：标题栏落在客户区顶部一条，中央与右下角仍保持空白。
                // ③-3：hover/pressed 由 WindowState 持有，绘制器只按状态画。
                state->m_titleBar.Draw(state->m_renderTarget, ClientWidthPixels(hwnd),
                                       MakeVisualState(*state));
                const HRESULT result = state->m_renderTarget->EndDraw();
                if (result == D2DERR_RECREATE_TARGET)
                {
                    // ③-4：画布作废——扔掉并请求重绘，下一帧重建（不在 EndDraw 内重建，避免重入）。
                    state->m_targetLost = true;
                    DiscardRenderTarget(state);
                    ::InvalidateRect(hwnd, nullptr, FALSE);
                }
                else if (SUCCEEDED(result) && state->m_dropAfterFrames > 0)
                {
                    // ③-4 测试注入：第 N 帧画完后主动作废画布，验证"丢失 → 重建"路径。
                    ++state->m_paintCount;
                    if (state->m_paintCount == state->m_dropAfterFrames)
                    {
                        state->m_targetLost = true;
                        DiscardRenderTarget(state);
                        ::InvalidateRect(hwnd, nullptr, FALSE);
                    }
                }
            }
        }
        ::EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_ERASEBKGND:
        // ③-1：背景由 D2D 绘制，阻止 GDI 擦除以免闪烁。
        return TRUE;
    case WM_SETTINGCHANGE:
        // ③-1：系统深浅主题切换广播，重读主题并重绘（#0438/#0478）。
        if (lParam != 0 && ::wcscmp(reinterpret_cast<const wchar_t*>(lParam), L"ImmersiveColorSet") == 0)
        {
            auto* state = GetState(hwnd);
            if (state != nullptr)
            {
                state->m_theme = ReadSystemTheme();
                ::InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        break;
    case WM_MOVE:
    {
        auto* state = GetState(hwnd);
        if (state != nullptr)
        {
            ::GetWindowRect(hwnd, &state->m_windowRect);
        }
        break;
    }
    case WM_NCDESTROY:
    {
        auto* state = GetState(hwnd);
        // ③-4：画布与图标位图都是设备相关资源；path/文字格式随 TitleBar 析构释放。
        DiscardRenderTarget(state);
        delete state;
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    }
    default:
        break;
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}
}  // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int)
{
    // ③-1：D2D 需要 COM。RAII 保证消息循环退出后 CoUninitialize。
    ComInitializer comScope;
    if (!comScope.IsInitialized())
    {
        return 1;
    }
    // ③-1：预热多线程 D2D 工厂，创建失败则无法绘制。
    if (GetD2DFactory() == nullptr)
    {
        return 1;
    }

    // DPI 感知 API 兜底（#0130）：manifest 已声明 PerMonitorV2 时此调用会失败，
    // 返回值忽略即可；只在 manifest 未生效的老系统上起作用。
    (void)::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // #0441：所有实例共用同一 AppUserModelID，任务栏合并成一个图标。
    // 失败时忽略——不影响窗口功能，仅任务栏合并行为退化。
    (void)::SetCurrentProcessExplicitAppUserModelID(kAppUserModelId);

    // ④-1：配置层初始化——定位目录（exe 目录优先，写不进去退 %APPDATA%\NopeView）、
    // 一次性探测可写性、读底稿、坏文件改名 .bak 后按首次启动。失败静默降级，
    // 窗口功能不受影响。
    NopeView::Settings::Store settings;
    settings.Initialize();

    // 扫描显示器，拿主屏工作区（#0485：工作区坐标，支持多屏负数）。
    const MonitorLayout layout = ScanMonitors(RECT{});
    if (!layout.m_hasPrimary)
    {
        return 1;
    }

    // 无历史状态：默认最大化（#0455/#0466）；测试注入用于验证还原态与失效态。
    RECT restoreRect = ComputeCenteredRect(layout.m_primaryWork);
    bool shouldMaximize = true;
    const TestMode testMode = ReadTestMode();
    if (testMode == TestMode::Restore)
    {
        shouldMaximize = false;
    }
    else if (testMode == TestMode::Invalid)
    {
        // 注入一个完全在任何显示器外的矩形，验证 #0481 拉回主屏居中。
        const RECT invalidRect{-5000, -5000, -4800, -4800};
        if (ScanMonitors(invalidRect).m_targetVisible)
        {
            return 2;
        }
        restoreRect = ComputeCenteredRect(layout.m_primaryWork);
        shouldMaximize = false;
    }

    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = MainWndProc;
    windowClass.hInstance = hInstance;
    windowClass.hIcon = ::LoadIconW(hInstance, MAKEINTRESOURCEW(1));
    windowClass.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hbrBackground = nullptr;
    windowClass.lpszClassName = kClassName;
    if (::RegisterClassW(&windowClass) == 0)
    {
        return 1;
    }

    // #0429：style 不含 WS_VISIBLE，隐藏创建；几何配置好后才 ShowWindow，避免闪烁。
    // ③-2：保留标准窗口样式（含 WS_CAPTION），标题栏绘制由 WM_NCCALCSIZE 接管——
    // 客户区覆盖后系统不再画标题栏，但边框/圆角/阴影/拖边缘/Snap 照常工作。
    // #0491：标题带序号，任务栏预览列表据此区分多个实例。
    const int instanceId = ReadNextInstanceId();
    const std::wstring windowTitle = MakeWindowTitle(instanceId);
    const int restoreWidth = restoreRect.right - restoreRect.left;
    const int restoreHeight = restoreRect.bottom - restoreRect.top;
    HWND hwnd = ::CreateWindowExW(0, kClassName, windowTitle.c_str(), WS_OVERLAPPEDWINDOW,
                                  restoreRect.left, restoreRect.top, restoreWidth, restoreHeight,
                                  nullptr, nullptr, hInstance, &settings);
    if (hwnd == nullptr)
    {
        return 1;
    }

    auto* state = GetState(hwnd);
    if (state != nullptr)
    {
        state->m_restoreRect = restoreRect;
        state->m_nextInstanceId = instanceId;
    }

    ::ShowWindow(hwnd, shouldMaximize ? SW_MAXIMIZE : SW_SHOW);

    // ④-1：磁盘上原本没有可用配置时，在窗口显示后按真实状态补写一次（首次生成）。
    // 放在 ShowWindow 之后，是为了让最大化状态已经经由 WM_SIZE 落到 state 上。
    if (state != nullptr && settings.NeedsFirstWrite())
    {
        SaveSettings(state->m_settings, *state);
    }

    MSG msg{};
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }

    return 0;
}
