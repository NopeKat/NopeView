// 进程入口、消息循环、窗口骨架与 D2D 渲染底座（②-1～②-4、③-1）。
// ②-3：首次显示策略——隐藏创建、主屏最大化、还原态 60% 工作区居中、
// 位置失效拉回。settings.json 读写在 ④-1/④-2，本阶段状态从内存默认值取。
// ②-4：多实例与退出流程——统一 AppUserModelID 合并任务栏图标、窗口标题带
// 序号区分预览、PostQuitMessage 干净退出、WM_QUERYENDSESSION 留标记。
// ③-1：D2D 渲染底座——COM 初始化、多线程工厂、HWND 渲染目标、客户区背景
// 跟随系统深浅主题（Fluent 2 令牌），中央与右下角保持空白。
#include <cstdlib>
#include <cwchar>
#include <string>
#include <windows.h>
#include <d2d1.h>
#include <shobjidl.h>

namespace
{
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

// Fluent 2 设计令牌（@fluentui/tokens@1.0.0-alpha.24，#0617）。
// colorNeutralBackground1：浅色 = white #FFFFFF，深色 = grey[16] #292929。
// 以 D2D1_COLOR_F 的 r/g/b/a 顺序抄录，0x29 = 41，41/255 ≈ 0.16078431。
constexpr D2D1_COLOR_F kBackgroundLight = {1.0f, 1.0f, 1.0f, 1.0f};
constexpr D2D1_COLOR_F kBackgroundDark = {41.0f / 255.0f, 41.0f / 255.0f, 41.0f / 255.0f, 1.0f};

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

enum class AppTheme
{
    Light,
    Dark,
};

// 读系统深浅主题：临时注入优先，其次注册表 AppsUseLightTheme（缺省浅色）。
AppTheme ReadSystemTheme()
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
};

WindowState* GetState(HWND hwnd)
{
    return reinterpret_cast<WindowState*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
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
        // ③-1：按客户区像素尺寸创建 HWND 渲染目标。
        RECT clientRect{};
        ::GetClientRect(hwnd, &clientRect);
        const D2D1_SIZE_U pixelSize{static_cast<UINT32>(clientRect.right - clientRect.left),
                                    static_cast<UINT32>(clientRect.bottom - clientRect.top)};
        ID2D1Factory* factory = GetD2DFactory();
        if (factory != nullptr && pixelSize.width > 0 && pixelSize.height > 0)
        {
            (void)factory->CreateHwndRenderTarget(
                D2D1::RenderTargetProperties(),
                D2D1::HwndRenderTargetProperties(hwnd, pixelSize),
                &state->m_renderTarget);
        }
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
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
            const D2D1_COLOR_F& background = state->m_theme == AppTheme::Dark
                                                 ? kBackgroundDark
                                                 : kBackgroundLight;
            state->m_renderTarget->BeginDraw();
            state->m_renderTarget->Clear(background);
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
