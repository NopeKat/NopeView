// settings.json 读写（#0462/#0463/#0465/#0467/#0479/#0482/#0563）。
// 这里管四件事：定位文件、探测可写性、读成值树、原子写盘；值树翻译成有语义的
// 字段（window / maximized / nextId）也在这里。
//
// 一次运行只认一个文件（#0639）：启动时探测一次程序目录，成功则本次运行读写都
// 走程序目录，失败则都走 %APPDATA%\NopeView。绝不允许"读到 A、写到 B"。
//
// 并发（④-3）：每次写盘都在一把按文件路径派生的进程间互斥体里完成，进锁后
// 重新读一遍磁盘做底稿——两个实例不会写坏文件，也不会用陈旧底稿把别人的号写回去。
#pragma once

#include <string>
#include <windows.h>

#include "json.h"

namespace NopeView::Settings
{
// 从文件读出来的东西（#0483 缺字段按默认值）。
struct Saved
{
    // window 四项齐全才为 true：缺一项即整块当"无历史"（④-2 决策），
    // 不逐项补默认——拼出来的矩形从没被任何一次真实运行产生过。
    bool m_hasGeometry = false;
    RECT m_restoreRect{};
    // 缺字段按最大化：与首次启动（#0455）一致；有值且不是最大化时，
    // 上面那组几何仍作为"还原目标"使用。
    bool m_maximized = true;
    // 下一个该用的号（#0493 缺省 1）：读出来直接就是本次窗口的号。
    int m_nextInstanceId = 1;
};

// 要写出去的内容：本次窗口的状态。序号由 Store 负责推进与兜底，
// 调用方只报"本次是几号"。
struct Placement
{
    RECT m_restoreRect{};
    bool m_maximized = false;
    // 本次窗口的号，只在写盘时发现文件里没有可用的 nextId 才用来兜底；
    // 正常情况下 nextId 由 TakeInstanceId 推进，关闭时原样保留。
    int m_instanceId = 1;
};

class Store
{
public:
    // 一次性初始化：定位目录（exe 目录优先，写不进去退 %APPDATA%\NopeView）、
    // 读文件、坏文件改名 .bak 后按首次启动。全程不抛异常，失败就静默降级。
    void Initialize();

    // 读出来的字段。未初始化、文件缺失、坏文件都会得到默认值（= 首次启动）。
    const Saved& GetSaved() const { return m_saved; }

    // 占号（#0647）：在锁内读一遍磁盘上的 nextId，立刻把「下一个号」写回，返回
    // 本次窗口的号。读号与写回在同一把锁里，同时启动的实例因此拿到不同号。
    // 拿不到锁、写不进去时返回读到的号（可能重号，见 ④-3 决策）。
    int TakeInstanceId();

    // 写几何与最大化：进锁 → 重读磁盘做底稿 → 只覆盖 version / window / maximized，
    // 别人的键原样带回去（#0636），nextId 保留文件里的值。临时文件 + 一步改名
    //（#0482），失败重试三次后静默（#0475）。
    void Write(const Placement& placement);

private:
    std::wstring m_directory;  // 本次运行认定的目录，空 = 没有可用位置
    std::wstring m_path;       // settings.json 全路径
    Saved m_saved;             // 读出来的字段（默认值 = 首次启动）
    bool m_usable = true;      // false = 本次运行不写盘（无位置，或读出错怕覆盖）
};
}  // namespace NopeView::Settings
