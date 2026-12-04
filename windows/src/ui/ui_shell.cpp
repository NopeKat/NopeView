#include "ui_shell.h"

#include <windows.h>

/*
 * P0 shell: one opaque top level window with a native message loop.
 * Direct2D painting, input mapping and event draining arrive with P1.
 * Mica and Acrylic are forbidden for this product, so the window stays fully
 * opaque and uses the system background brush.
 */

namespace {

constexpr wchar_t kWindowClassName[] = L"NopeViewMainWindow";
constexpr wchar_t kWindowTitle[] = L"NopeView";
constexpr int kDefaultWidth = 1200;
constexpr int kDefaultHeight = 800;

LRESULT CALLBACK MainWindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }

    return DefWindowProcW(window, message, wparam, lparam);
}

/* Places the window in the centre of the primary work area instead of CW_USEDEFAULT cascade. */
void CenterOnPrimaryWorkArea(HWND window, int width, int height) {
    RECT work_area{};
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work_area, 0) == FALSE) {
        return;
    }

    const int left = work_area.left + ((work_area.right - work_area.left) - width) / 2;
    const int top = work_area.top + ((work_area.bottom - work_area.top) - height) / 2;
    SetWindowPos(window, nullptr, left, top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

bool RegisterMainWindowClass(HINSTANCE instance) {
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.style = CS_HREDRAW | CS_VREDRAW;
    window_class.lpfnWndProc = MainWindowProc;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    window_class.lpszClassName = kWindowClassName;

    if (RegisterClassExW(&window_class) != 0) {
        return true;
    }

    return GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

} // namespace

extern "C" int nopeview_ui_run(void* instance, int show_command) {
    const HINSTANCE hinstance = static_cast<HINSTANCE>(instance);
    if (hinstance == nullptr) {
        return 1;
    }

    if (!RegisterMainWindowClass(hinstance)) {
        return 1;
    }

    HWND window = CreateWindowExW(0,
                                  kWindowClassName,
                                  kWindowTitle,
                                  WS_OVERLAPPEDWINDOW,
                                  CW_USEDEFAULT,
                                  CW_USEDEFAULT,
                                  kDefaultWidth,
                                  kDefaultHeight,
                                  nullptr,
                                  nullptr,
                                  hinstance,
                                  nullptr);
    if (window == nullptr) {
        UnregisterClassW(kWindowClassName, hinstance);
        return 1;
    }

    CenterOnPrimaryWorkArea(window, kDefaultWidth, kDefaultHeight);
    ShowWindow(window, show_command);
    UpdateWindow(window);

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    UnregisterClassW(kWindowClassName, hinstance);
    return static_cast<int>(message.wParam);
}
