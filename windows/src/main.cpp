// 进程入口、消息循环、窗口骨架与 D2D 渲染底座（②-1～②-4、③-1、③-2）。
// ②-3：首次显示策略——隐藏创建、主屏最大化、还原态 60% 工作区居中、
// 位置失效拉回。settings.json 读写在 ④-1/④-2，本阶段状态从内存默认值取。
// ②-4：多实例与退出流程——统一 AppUserModelID 合并任务栏图标、窗口标题带
// 序号区分预览、PostQuitMessage 干净退出、WM_QUERYENDSESSION 留标记。
// ③-1：D2D 渲染底座——COM 初始化、多线程工厂、HWND 渲染目标、客户区背景
// 跟随系统深浅主题（Fluent 2 令牌），中央与右下角保持空白。
// ③-2：自绘标题栏——WM_NCCALCSIZE 去掉系统标题栏、DirectWrite 文字、
// D2D path 矢量按钮图标、基本点击与拖动；系统边框/圆角/阴影保留。
#include <cstdlib>
#include <cwchar>
#include <string>
#include <windows.h>
#include <windowsx.h>
#include <d2d1.h>
#include <shobjidl.h>

#include "theme.h"
#include "titlebar.h"

namespace
{
using NopeViewTheme::AppTheme;

constexpr const wchar_t kClassName[] = L"NopeView";
// #0441：所有实例共用同一 AppUserModelID，任务栏合并为一个图标。
constexpr const wchar_t kAppUserModelId[] = L"NopeView";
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
};

WindowState* GetState(HWND hwnd)
{
    return reinterpret_cast<WindowState*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

float ClientWidth(HWND hwnd)
{
    RECT client{};
    ::GetClientRect(hwnd, &client);
    return static_cast<float>(client.right - client.left);
}

// ③-3：标题栏条带判定（含按钮区与空白区），坐标为转换后的客户区坐标。
bool IsInTitleBarBand(const WindowState& state, float x, float y)
{
    return x >= 0.0f && y >= 0.0f && y < state.m_titleBar.Height();
}

// ③-3：hover 状态收口。WM_MOUSEMOVE（客户区坐标）与 WM_NCMOUSEMOVE（屏幕坐标经
// ScreenToClient 转换）都走这里——标题栏空白区属非客户区、按钮区属客户区，两套
// 消息各判一次会让状态不一致（比如从按钮滑到空白处 hover 卡住不消失）。
void UpdateHover(HWND hwnd, WindowState* state, float x, float y)
{
    if (state == nullptr)
    {
        return;
    }
    const float width = ClientWidth(hwnd);

    // #0414：按下期间一旦移出按钮就取消按下态，之后不给任何反馈；
    // 移回来只恢复悬停（hover），不恢复按下态，必须重新按下才算数。
    if (state->m_pressedButton != NopeView::TitleBar::Button::None)
    {
        if (state->m_titleBar.HitTest(x, y, width) != state->m_pressedButton)
        {
            state->m_pressedButton = NopeView::TitleBar::Button::None;
            state->m_hoverButton = NopeView::TitleBar::Button::None;
            ::InvalidateRect(hwnd, nullptr, FALSE);
        }
        return;
    }

    // #0409：失焦窗口不给 hover 反馈。
    const NopeView::TitleBar::Button hovered =
        state->m_active ? state->m_titleBar.HitTest(x, y, width)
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

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
    case WM_CREATE:
    {
        auto* state = new WindowState{};
        state->m_hwnd = hwnd;
        ::GetWindowRect(hwnd, &state->m_windowRect);
        state->m_restoreRect = state->m_windowRect;
        state->m_theme = ReadSystemTheme();
        // 先绑定状态：下面的 SetWindowPos 会同步重入 WM_NCCALCSIZE / WM_SIZE，
        // 重入时 GetState 必须已经能拿到对象。
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        // ③-2：创建期强制触发一次 WM_NCCALCSIZE。MSDN《Custom Window Frame Using
        // DWM》明确要求：处理 WM_NCCALCSIZE 的结果在客户区被 resize 之前不可见，
        // 初始视图仍会显示系统标题栏，必须用 SetWindowPos + SWP_FRAMECHANGED 触发。
        ::SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                       SWP_FRAMECHANGED | SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        // ③-1：按客户区像素尺寸创建 HWND 渲染目标（此时客户区已扩展到整个窗口）。
        RECT clientRect{};
        ::GetClientRect(hwnd, &clientRect);
        const D2D1_SIZE_U pixelSize{static_cast<UINT32>(clientRect.right - clientRect.left),
                                    static_cast<UINT32>(clientRect.bottom - clientRect.top)};
        ID2D1Factory* factory = GetD2DFactory();
        if (factory != nullptr && pixelSize.width > 0 && pixelSize.height > 0)
        {
            // ③-2：固定 96 DPI，让 D2D 逻辑单位与物理像素 1:1，与 GetClientRect /
            // GetSystemMetrics 的返回值量纲一致。（默认跟随桌面 DPI，在高缩放下会
            // 让逻辑画布只有物理尺寸的一半，按钮被算到画布外。）
            // 完整 DIP 布局与 per-monitor 缩放在 ③-4 统一处理。
            const D2D1_RENDER_TARGET_PROPERTIES renderTargetProps = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
                96.0f, 96.0f);
            (void)factory->CreateHwndRenderTarget(
                renderTargetProps,
                D2D1::HwndRenderTargetProperties(hwnd, pixelSize),
                &state->m_renderTarget);
            // ③-2：标题栏依赖渲染目标（图标位图）与工厂（path geometry）。
            (void)state->m_titleBar.Initialize(factory, state->m_renderTarget,
                                               reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(hwnd, GWLP_HINSTANCE)));
        }
        return 0;
    }
    case WM_GETMINMAXINFO:
    {
        auto* minMaxInfo = reinterpret_cast<MINMAXINFO*>(lParam);
        RECT windowRect{};
        ::GetWindowRect(hwnd, &windowRect);
        const int windowWidth = windowRect.right - windowRect.left;
        const int windowHeight = windowRect.bottom - windowRect.top;
        if (windowWidth >= windowHeight)
        {
            minMaxInfo->ptMinTrackSize.x = kMinLandscapeWidth;
            minMaxInfo->ptMinTrackSize.y = kMinLandscapeHeight;
        }
        else
        {
            minMaxInfo->ptMinTrackSize.x = kMinLandscapeHeight;
            minMaxInfo->ptMinTrackSize.y = kMinLandscapeWidth;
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
        // 边框命中厚度：暂用系统度量，③-4 再按显示器 DPI 校准。
        const int borderX =
            ::GetSystemMetrics(SM_CXSIZEFRAME) + ::GetSystemMetrics(SM_CXPADDEDBORDER);
        const int borderY =
            ::GetSystemMetrics(SM_CYSIZEFRAME) + ::GetSystemMetrics(SM_CXPADDEDBORDER);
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

        auto* state = GetState(hwnd);
        if (state != nullptr)
        {
            POINT client{point.x, point.y};
            if (::ScreenToClient(hwnd, &client) != FALSE)
            {
                RECT clientRect{};
                ::GetClientRect(hwnd, &clientRect);
                const float width = static_cast<float>(clientRect.right - clientRect.left);
                // 按钮区域留给本窗口自己处理点击；标题栏其余部分交系统拖动/双击最大化。
                if (state->m_titleBar.HitTest(static_cast<float>(client.x),
                                              static_cast<float>(client.y), width) !=
                    NopeView::TitleBar::Button::None)
                {
                    return HTCLIENT;
                }
                if (state->m_titleBar.IsInTitleBar(static_cast<float>(client.x),
                                                   static_cast<float>(client.y), width))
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
                state->m_titleBar.HitTest(static_cast<float>(point.x),
                                          static_cast<float>(point.y),
                                          ClientWidth(hwnd)) != NopeView::TitleBar::Button::None)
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
            const float width = ClientWidth(hwnd);
            const NopeView::TitleBar::Button button =
                state->m_titleBar.HitTest(static_cast<float>(GET_X_LPARAM(lParam)),
                                          static_cast<float>(GET_Y_LPARAM(lParam)), width);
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
            const float width = ClientWidth(hwnd);
            const NopeView::TitleBar::Button released =
                state->m_titleBar.HitTest(static_cast<float>(GET_X_LPARAM(lParam)),
                                          static_cast<float>(GET_Y_LPARAM(lParam)), width);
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
            UpdateHover(hwnd, state, static_cast<float>(GET_X_LPARAM(lParam)),
                        static_cast<float>(GET_Y_LPARAM(lParam)));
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
                UpdateHover(hwnd, state, static_cast<float>(point.x),
                            static_cast<float>(point.y));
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
            if (converted &&
                IsInTitleBarBand(*state, static_cast<float>(point.x), static_cast<float>(point.y)))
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
                IsInTitleBarBand(*state, static_cast<float>(point.x), static_cast<float>(point.y)))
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
        // #0479：关机/注销时补写配置——settings.json 在 ④-1/④-2 接入，
        // 本阶段先返回 TRUE 允许关机，真正写盘留到 ④ 阶段。
        return TRUE;
    case WM_DESTROY:
        // #0425：关闭按钮与 Alt+F4 都走 WM_CLOSE → 默认销毁 → WM_DESTROY，
        // 在此 PostQuitMessage 结束消息循环；状态对象在 WM_NCDESTROY 清理。
        ::PostQuitMessage(0);
        return 0;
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
            if (state->m_renderTarget != nullptr && wParam != SIZE_MINIMIZED)
            {
                const D2D1_SIZE_U pixelSize{static_cast<UINT32>(LOWORD(lParam)),
                                            static_cast<UINT32>(HIWORD(lParam))};
                if (pixelSize.width > 0 && pixelSize.height > 0)
                {
                    (void)state->m_renderTarget->Resize(pixelSize);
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
        if (state != nullptr && state->m_renderTarget != nullptr)
        {
            state->m_renderTarget->BeginDraw();
            state->m_renderTarget->Clear(NopeViewTheme::Background(state->m_theme));
            // ③-2：标题栏落在客户区顶部一条，中央与右下角仍保持空白。
            // ③-3：hover/pressed 由 WindowState 持有，绘制器只按状态画。
            state->m_titleBar.Draw(state->m_renderTarget, ClientWidth(hwnd), state->m_active,
                                   state->m_maximized, state->m_theme, state->m_hoverButton,
                                   state->m_pressedButton);
            (void)state->m_renderTarget->EndDraw();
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
        if (state != nullptr && state->m_renderTarget != nullptr)
        {
            state->m_renderTarget->Release();
            state->m_renderTarget = nullptr;
        }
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
    const std::wstring windowTitle = MakeWindowTitle(ReadNextInstanceId());
    const int restoreWidth = restoreRect.right - restoreRect.left;
    const int restoreHeight = restoreRect.bottom - restoreRect.top;
    HWND hwnd = ::CreateWindowExW(0, kClassName, windowTitle.c_str(), WS_OVERLAPPEDWINDOW,
                                  restoreRect.left, restoreRect.top, restoreWidth, restoreHeight,
                                  nullptr, nullptr, hInstance, nullptr);
    if (hwnd == nullptr)
    {
        return 1;
    }

    auto* state = GetState(hwnd);
    if (state != nullptr)
    {
        state->m_restoreRect = restoreRect;
    }

    ::ShowWindow(hwnd, shouldMaximize ? SW_MAXIMIZE : SW_SHOW);

    MSG msg{};
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }

    return 0;
}
