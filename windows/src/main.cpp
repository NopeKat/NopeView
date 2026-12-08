// 进程入口、消息循环与窗口骨架（②-1/②-2/②-3/②-4）。
// ②-3：首次显示策略——隐藏创建、主屏最大化、还原态 60% 工作区居中、
// 位置失效拉回。settings.json 读写在 ④-1/④-2，本阶段状态从内存默认值取。
// ②-4：多实例与退出流程——统一 AppUserModelID 合并任务栏图标、窗口标题带
// 序号区分预览、PostQuitMessage 干净退出、WM_QUERYENDSESSION 留标记。
#include <cstdlib>
#include <cwchar>
#include <string>
#include <windows.h>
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

enum class TestMode
{
    None,
    Restore,
    Invalid,
};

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
        }
        break;
    }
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
