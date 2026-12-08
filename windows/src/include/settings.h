// ④-1：settings.json 读写框架（#0462/#0463/#0465/#0467/#0479/#0482/#0563）。
// 只做四件事：定位文件、探测可写性、读成值树、原子写盘。字段怎么用是 ④-2 的事。
// ④-1 只写不读：启动时把文件读成树当"底稿"（为了保住不认识的键、判 version、
// 判坏文件），但不把里面的几何/状态应用到窗口——恢复逻辑整体留 ④-2。
//
// 一次运行只认一个文件（#0639）：启动时探测一次程序目录，成功则本次运行读写都
// 走程序目录，失败则都走 %APPDATA%\NopeView。绝不允许"读到 A、写到 B"。
#pragma once

#include <string>
#include <windows.h>

#include "json.h"

namespace NopeView::Settings
{
// 文件里属于本程序的全部字段。④-2 起它也由文件读出来；④-1 只把它往外写。
struct Placement
{
    RECT m_restoreRect{};
    bool m_maximized = false;
    int m_nextInstanceId = 1;
};

class Store
{
public:
    // 一次性初始化：定位目录（exe 目录优先，写不进去退 %APPDATA%\NopeView）、
    // 读文件、坏文件改名 .bak 后按首次启动。全程不抛异常，失败就静默降级。
    void Initialize();

    // 磁盘上原本没有可用文件：调用方在窗口显示后按真实状态补写一次（首次生成）。
    bool NeedsFirstWrite() const { return m_needsFirstWrite; }

    // 写盘：以启动时读进来的树为底稿，只覆盖 version / window / maximized / nextId，
    // 别的键原样带回去（#0636）。临时文件 + 一步改名（#0482）；失败静默（#0475）。
    void Write(const Placement& placement);

private:
    std::wstring m_directory;        // 本次运行认定的目录，空 = 没有可用位置
    std::wstring m_path;             // settings.json 全路径
    Json::Value m_root;              // 底稿：读进来的树，或新建的空对象
    bool m_needsFirstWrite = false;  // 文件缺失 / 坏文件：需要首次生成
    bool m_usable = true;            // false = 本次运行不写盘（无位置，或读出错怕覆盖）
};
}  // namespace NopeView::Settings
