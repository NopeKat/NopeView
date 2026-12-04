#include "ui_shell.h"
#include "ui_renderer.h"

#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <iterator>
#include <new>
#include <string>
#include <vector>

/*
 * P1 shell: one window, one image. The kernel decodes on its own pool and reports
 * through the event queue; this file only drains, maps input onto the view handle
 * and asks Direct2D to paint. Mica and Acrylic stay forbidden, so the window is
 * fully opaque.
 */

namespace
{

    constexpr wchar_t kWindowClassName[] = L"NopeViewMainWindow";
    constexpr wchar_t kWindowTitle[] = L"NopeView";
    constexpr int kDefaultWidth = 1200;
    constexpr int kDefaultHeight = 800;
    constexpr UINT kMessageWake = WM_APP + 1;
    constexpr double kStatusBarHeight = 26.0;
    constexpr double kWheelStep = 1.2;

    struct ShellState
    {
        HWND window = nullptr;
        nopeview_runtime_t runtime = nullptr;
        nopeview_task_t pool = nullptr;
        nopeview_event_queue_t events = nullptr;
        nopeview_cancel_token_t token = nullptr;
        nopeview_document_t document = nullptr;
        nopeview_view_t view = nullptr;
        nopeview_image_t image{};
        nopeview_document_info_t info{};
        bool has_image = false;
        std::uint64_t request_id = 0;
        bool dragging = false;
        POINT drag_origin{};
        std::wstring status;
        std::wstring notice;
        nopeview::ui::Renderer renderer;
    };

    const wchar_t* FormatLabel(const std::int32_t format)
    {
        switch (format)
        {
            case NOPEVIEW_FORMAT_BMP:
                return L"BMP";
            case NOPEVIEW_FORMAT_PNG:
                return L"PNG";
            case NOPEVIEW_FORMAT_JPEG:
                return L"JPEG";
            case NOPEVIEW_FORMAT_GIF:
                return L"GIF";
            case NOPEVIEW_FORMAT_TIFF:
                return L"TIFF";
            case NOPEVIEW_FORMAT_ICO:
                return L"ICO";
            default:
                return L"Unknown";
        }
    }

    std::wstring FormatBytes(const std::uint64_t bytes)
    {
        wchar_t buffer[64] = {};

        if (bytes >= 1024ull * 1024ull * 1024ull)
        {
            std::swprintf(buffer, std::size(buffer), L"%.2f GB",
                          static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
        }
        else if (bytes >= 1024ull * 1024ull)
        {
            std::swprintf(buffer, std::size(buffer), L"%.2f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
        }
        else if (bytes >= 1024ull)
        {
            std::swprintf(buffer, std::size(buffer), L"%.1f KB", static_cast<double>(bytes) / 1024.0);
        }
        else
        {
            std::swprintf(buffer, std::size(buffer), L"%llu B", static_cast<unsigned long long>(bytes));
        }

        return buffer;
    }

    ShellState* StateOf(const HWND window)
    {
        return reinterpret_cast<ShellState*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    }

    void Invalidate(ShellState& state)
    {
        InvalidateRect(state.window, nullptr, FALSE);
    }

    /* Zeroed state, so the renderer knows there is nothing to draw. */
    nopeview_view_state_t CurrentViewState(ShellState& state)
    {
        nopeview_view_state_t view_state{};
        view_state.struct_size = sizeof(view_state);
        view_state.struct_version = NOPEVIEW_VIEW_STATE_STRUCT_VERSION;

        if (state.view != nullptr)
        {
            nopeview_view_get_state(state.view, &view_state);
        }

        return view_state;
    }

    void UpdateStatus(ShellState& state)
    {
        if (!state.has_image)
        {
            state.status.clear();
            return;
        }

        const nopeview_view_state_t view_state = CurrentViewState(state);

        wchar_t zoom_text[32] = {};
        std::swprintf(zoom_text, std::size(zoom_text), L"%.0f%%", view_state.zoom * 100.0);

        const std::wstring size_text = FormatBytes(state.info.file_size);

        wchar_t buffer[256] = {};
        std::swprintf(buffer, std::size(buffer), L"%u × %u   ·   %ls   ·   %ls   ·   %ls", state.info.width,
                      state.info.height, FormatLabel(state.info.format), size_text.c_str(), zoom_text);

        state.status = buffer;
    }

    void ResetDocument(ShellState& state)
    {
        if (state.view != nullptr)
        {
            nopeview_view_destroy(state.view);
            state.view = nullptr;
        }

        if (state.document != nullptr)
        {
            nopeview_document_close(state.document);
            state.document = nullptr;
        }

        state.image = nopeview_image_t();
        state.info = nopeview_document_info_t();
        state.has_image = false;
        state.renderer.ClearImage();
    }

    void UpdateLayout(ShellState& state)
    {
        RECT client{};
        if (GetClientRect(state.window, &client) == FALSE)
        {
            return;
        }

        const double width = std::max(0L, client.right - client.left);
        const double height = std::max(0L, client.bottom - client.top);

        state.renderer.Resize(static_cast<UINT>(width), static_cast<UINT>(height));

        if (state.view != nullptr)
        {
            const double image_height = std::max(0.0, height - kStatusBarHeight);
            nopeview_view_set_viewport(state.view, width, image_height);
            UpdateStatus(state);
        }
    }

    void HandleEvent(ShellState& state, const nopeview_event_t& event)
    {
        /* An answer for an image that is no longer current: drop it. */
        if (event.request_id != state.request_id)
        {
            if (event.document != nullptr)
            {
                nopeview_document_close(event.document);
            }

            return;
        }

        if (event.type == NOPEVIEW_EVENT_DOCUMENT_READY)
        {
            ResetDocument(state);
            state.document = event.document;

            state.image.struct_size = sizeof(state.image);
            state.image.struct_version = NOPEVIEW_IMAGE_STRUCT_VERSION;
            state.info.struct_size = sizeof(state.info);
            state.info.struct_version = NOPEVIEW_DOCUMENT_INFO_STRUCT_VERSION;

            if (nopeview_document_get_image(state.document, &state.image) != NOPEVIEW_OK ||
                nopeview_document_get_info(state.document, &state.info) != NOPEVIEW_OK ||
                nopeview_view_create(state.document, &state.view) != NOPEVIEW_OK)
            {
                ResetDocument(state);
                state.notice = L"The image cannot be displayed.";
                Invalidate(state);
                return;
            }

            state.has_image = true;
            state.notice.clear();
            state.renderer.SetImage(&state.image);

            UpdateLayout(state);
            nopeview_view_fit(state.view);
            UpdateStatus(state);
            Invalidate(state);
            return;
        }

        if (event.type == NOPEVIEW_EVENT_DOCUMENT_FAILED)
        {
            ResetDocument(state);

            if (event.result == NOPEVIEW_ERR_CANCELLED)
            {
                Invalidate(state);
                return;
            }

            state.notice = event.message[0] != L'\0' ? event.message : L"The image cannot be opened.";
            Invalidate(state);
        }
    }

    void DrainEvents(ShellState& state)
    {
        nopeview_event_t events[8] = {};
        std::size_t count = 0;

        while (nopeview_event_queue_poll(state.events, events, std::size(events), &count) == NOPEVIEW_OK && count > 0)
        {
            for (std::size_t index = 0; index < count; ++index)
            {
                HandleEvent(state, events[index]);
            }
        }
    }

    void OpenPath(ShellState& state, const std::wstring& path)
    {
        if (path.empty())
        {
            return;
        }

        /* Supersede the previous request instead of letting it finish. */
        if (state.token != nullptr)
        {
            nopeview_cancel_token_cancel(state.token);
            nopeview_cancel_token_destroy(state.token);
            state.token = nullptr;
        }

        ++state.request_id;

        if (nopeview_cancel_token_create(state.request_id, &state.token) != NOPEVIEW_OK || state.token == nullptr)
        {
            state.notice = L"The request cannot be created.";
            Invalidate(state);
            return;
        }

        const nopeview_result_t result = nopeview_document_open_async(state.pool, path.c_str(), NOPEVIEW_PRIORITY_HIGH,
                                                                      state.token, state.events, state.request_id);
        if (result != NOPEVIEW_OK)
        {
            wchar_t message[512] = {};
            nopeview_get_error(message, std::size(message));
            state.notice = message;
            Invalidate(state);
            return;
        }

        if (state.has_image)
        {
            state.status = L"Loading…";
        }
        else
        {
            state.notice = L"Loading…";
        }

        Invalidate(state);
    }

    void HandleDrop(ShellState& state, const HDROP drop)
    {
        const UINT file_count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        if (file_count > 0)
        {
            const UINT length = DragQueryFileW(drop, 0, nullptr, 0);
            if (length > 0)
            {
                std::vector<wchar_t> buffer(static_cast<std::size_t>(length) + 1, L'\0');
                if (DragQueryFileW(drop, 0, buffer.data(), length + 1) == length)
                {
                    OpenPath(state, std::wstring(buffer.data(), length));
                }
            }
        }

        DragFinish(drop);
    }

    void ZoomFromWheel(ShellState& state, const WPARAM wparam, const LPARAM lparam)
    {
        if (state.view == nullptr)
        {
            return;
        }

        const short delta = GET_WHEEL_DELTA_WPARAM(wparam);
        if (delta == 0)
        {
            return;
        }

        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(state.window, &point);

        const double factor = std::pow(kWheelStep, static_cast<double>(delta) / WHEEL_DELTA);
        nopeview_view_zoom_at(state.view, factor, static_cast<double>(point.x), static_cast<double>(point.y));

        UpdateStatus(state);
        Invalidate(state);
    }

    LRESULT CALLBACK MainWindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
    {
        ShellState* state = StateOf(window);

        switch (message)
        {
            case WM_PAINT:
            {
                PAINTSTRUCT paint{};
                BeginPaint(window, &paint);

                if (state != nullptr)
                {
                    state->renderer.Draw(CurrentViewState(*state), state->status, state->notice);
                }

                EndPaint(window, &paint);
                return 0;
            }
            case WM_ERASEBKGND:
                return 1;
            case WM_SIZE:
                if (state != nullptr)
                {
                    state->renderer.Resize(LOWORD(lparam), HIWORD(lparam));
                    UpdateLayout(*state);
                    Invalidate(*state);
                }
                return 0;
            case kMessageWake:
                if (state != nullptr)
                {
                    DrainEvents(*state);
                }
                return 0;
            case WM_MOUSEWHEEL:
                if (state != nullptr)
                {
                    ZoomFromWheel(*state, wparam, lparam);
                }
                return 0;
            case WM_LBUTTONDOWN:
                if (state != nullptr && state->view != nullptr)
                {
                    SetCapture(window);
                    state->dragging = true;
                    state->drag_origin = POINT{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                }
                return 0;
            case WM_MOUSEMOVE:
                if (state != nullptr && state->dragging)
                {
                    const POINT current{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                    const double delta_x = static_cast<double>(current.x - state->drag_origin.x);
                    const double delta_y = static_cast<double>(current.y - state->drag_origin.y);

                    if (delta_x != 0.0 || delta_y != 0.0)
                    {
                        nopeview_view_pan(state->view, delta_x, delta_y);
                        state->drag_origin = current;
                        Invalidate(*state);
                    }
                }
                return 0;
            case WM_LBUTTONUP:
                if (state != nullptr && state->dragging)
                {
                    state->dragging = false;
                    ReleaseCapture();
                }
                return 0;
            case WM_LBUTTONDBLCLK:
                if (state != nullptr && state->view != nullptr)
                {
                    nopeview_view_toggle_fit_actual(state->view);
                    UpdateStatus(*state);
                    Invalidate(*state);
                }
                return 0;
            case WM_KEYDOWN:
                if (wparam == VK_ESCAPE)
                {
                    PostMessageW(window, WM_CLOSE, 0, 0);
                    return 0;
                }
                break;
            case WM_DROPFILES:
                if (state != nullptr)
                {
                    HandleDrop(*state, reinterpret_cast<HDROP>(wparam));
                }
                else
                {
                    DragFinish(reinterpret_cast<HDROP>(wparam));
                }
                return 0;
            case WM_CLOSE:
                DestroyWindow(window);
                return 0;
            case WM_DESTROY:
                if (state != nullptr)
                {
                    /* Decision #0086: cancel everything, then join the workers. */
                    nopeview_cancel_all();

                    ResetDocument(*state);

                    if (state->token != nullptr)
                    {
                        nopeview_cancel_token_destroy(state->token);
                        state->token = nullptr;
                    }

                    if (state->events != nullptr)
                    {
                        nopeview_event_queue_set_wakeup_target(state->events, nullptr, 0);
                    }

                    if (state->pool != nullptr)
                    {
                        nopeview_task_pool_destroy(state->pool);
                        state->pool = nullptr;
                    }

                    if (state->events != nullptr)
                    {
                        nopeview_event_queue_destroy(state->events);
                        state->events = nullptr;
                    }

                    DragAcceptFiles(window, FALSE);
                    SetWindowLongPtrW(window, GWLP_USERDATA, 0);
                    delete state;
                }

                PostQuitMessage(0);
                return 0;
            default:
                break;
        }

        return DefWindowProcW(window, message, wparam, lparam);
    }

    /* Places the window in the centre of the primary work area. */
    void CenterOnPrimaryWorkArea(const HWND window, const int width, const int height)
    {
        RECT work_area{};
        if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work_area, 0) == FALSE)
        {
            return;
        }

        const int left = work_area.left + ((work_area.right - work_area.left) - width) / 2;
        const int top = work_area.top + ((work_area.bottom - work_area.top) - height) / 2;
        SetWindowPos(window, nullptr, left, top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    /* Keeps the first window inside the work area, which matters on small displays. */
    void FitToWorkArea(int* width, int* height)
    {
        RECT work_area{};
        if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work_area, 0) == FALSE)
        {
            return;
        }

        const int available_width = (work_area.right - work_area.left) - 80;
        const int available_height = (work_area.bottom - work_area.top) - 80;
        *width = std::min(*width, std::max(320, available_width));
        *height = std::min(*height, std::max(240, available_height));
    }

    bool RegisterMainWindowClass(const HINSTANCE instance)
    {
        WNDCLASSEXW window_class{};
        window_class.cbSize = sizeof(window_class);
        window_class.style = CS_HREDRAW | CS_VREDRAW;
        window_class.lpfnWndProc = MainWindowProc;
        window_class.hInstance = instance;
        window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        window_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        window_class.lpszClassName = kWindowClassName;

        if (RegisterClassExW(&window_class) != 0)
        {
            return true;
        }

        return GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }

    /* Creates the kernel side of the shell; returns false when it cannot start. */
    bool InitializeKernelSide(ShellState& state)
    {
        if (nopeview_task_pool_create(0, &state.pool) != NOPEVIEW_OK || state.pool == nullptr)
        {
            return false;
        }

        if (nopeview_event_queue_create(&state.events) != NOPEVIEW_OK || state.events == nullptr)
        {
            return false;
        }

        if (nopeview_event_queue_set_wakeup_target(state.events, state.window, kMessageWake) != NOPEVIEW_OK)
        {
            return false;
        }

        return true;
    }

} // namespace

extern "C" int nopeview_ui_run(void* instance,
                               int show_command,
                               nopeview_runtime_t runtime,
                               const wchar_t* initial_path)
{
    const HINSTANCE hinstance = static_cast<HINSTANCE>(instance);
    if (hinstance == nullptr || runtime == nullptr)
    {
        return 1;
    }

    if (!RegisterMainWindowClass(hinstance))
    {
        return 1;
    }

    int window_width = kDefaultWidth;
    int window_height = kDefaultHeight;
    FitToWorkArea(&window_width, &window_height);

    HWND window = CreateWindowExW(WS_EX_ACCEPTFILES, kWindowClassName, kWindowTitle, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                                  CW_USEDEFAULT, window_width, window_height, nullptr, nullptr, hinstance, nullptr);
    if (window == nullptr)
    {
        UnregisterClassW(kWindowClassName, hinstance);
        return 1;
    }

    auto* state = new (std::nothrow) ShellState();
    if (state == nullptr)
    {
        DestroyWindow(window);
        UnregisterClassW(kWindowClassName, hinstance);
        return 1;
    }

    state->window = window;
    state->runtime = runtime;

    if (!state->renderer.Initialize(window) || !InitializeKernelSide(*state))
    {
        delete state;
        DestroyWindow(window);
        UnregisterClassW(kWindowClassName, hinstance);
        return 1;
    }

    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
    DragAcceptFiles(window, TRUE);

    CenterOnPrimaryWorkArea(window, window_width, window_height);
    ShowWindow(window, show_command);
    UpdateWindow(window);

    UpdateLayout(*state);

    if (initial_path != nullptr && initial_path[0] != L'\0')
    {
        OpenPath(*state, std::wstring(initial_path));
    }

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    UnregisterClassW(kWindowClassName, hinstance);
    return static_cast<int>(message.wParam);
}
