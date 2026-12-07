// 临时入口：仅用于让工程在 ①-2 阶段能编译通过。
// 正式的 wWinMain 与消息循环将在 ②-1 阶段实现。
#include <windows.h>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    return 0;
}
