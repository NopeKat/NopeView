// 进程入口与消息循环（②-1）。
// 本阶段只搭骨架：不注册窗口类、不创建窗口（那是 ②-2/②-3 的活）。
// 没有窗口时 GetMessage 会阻塞等待，进程常驻且空闲 CPU 接近 0。
#include <windows.h>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    // DPI 感知 API 兜底（#0130）：manifest 已声明 PerMonitorV2 时此调用会失败，
    // 返回值忽略即可；只在 manifest 未生效的老系统上起作用。
    (void)::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    MSG msg{};
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }

    return 0;
}
