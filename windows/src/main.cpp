// 进程入口、消息循环与窗口骨架（②-1/②-2）。
// 本阶段：注册共用 WNDCLASS、创建朴素窗口，验证 USERDATA 绑定、
// 最小尺寸与 Alt+Space 屏蔽；窗口尺寸/位置的显示策略在 ②-3 实现。
#include <windows.h>

namespace
{
constexpr const wchar_t kClassName[] = L"NopeView";
constexpr int kMinLandscapeWidth = 640;
constexpr int kMinLandscapeHeight = 360;

struct WindowState
{
    HWND m_hwnd = nullptr;
    RECT m_windowRect{};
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
    case WM_SIZE:
    {
        auto* state = GetState(hwnd);
        if (state != nullptr)
        {
            state->m_maximized = (wParam == SIZE_MAXIMIZED);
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

    HWND hwnd = ::CreateWindowExW(0, kClassName, L"NopeView", WS_OVERLAPPEDWINDOW,
                                  CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                  nullptr, nullptr, hInstance, nullptr);
    if (hwnd == nullptr)
    {
        return 1;
    }
    ::ShowWindow(hwnd, SW_SHOW);

    MSG msg{};
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }

    return 0;
}
