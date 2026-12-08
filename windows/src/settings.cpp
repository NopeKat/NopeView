// settings.json 读写实现。
// 定位、探测、读、写四件事在这里；字段语义（哪些算坏文件、缺项怎么降级）也在
// 这里，因为"什么算坏"必须先于"怎么用"；恢复逻辑在 main.cpp。
#include "settings.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <string>
#include <utility>

#include <shlobj.h>  // SHGetKnownFolderPath / FOLDERID_RoamingAppData

namespace NopeView::Settings
{
namespace
{
// 文件格式版本（#0638）：读到更高版本说明是别的程序版本写的，语义可能已变，
// 按"不认识的文件"处理（#0634 整份作废），原文件留 .bak。
constexpr int kSchemaVersion = 1;
constexpr int kMinInstanceId = 1;
constexpr int kMaxInstanceId = 9999;
// 配置文件是几个数字，不该长到 KB 级；给个上限防手滑指向大文件。
constexpr std::size_t kMaxFileBytes = 4 * 1024 * 1024;
// 坐标/尺寸的合理上限：排除 1e308 这类能塞进 double、却放不进 int 的值。
constexpr double kCoordinateLimit = 2000000000.0;

constexpr const wchar_t kFileName[] = L"settings.json";
constexpr const wchar_t kTempFileName[] = L"settings.json.tmp";
constexpr const wchar_t kBackupFileName[] = L"settings.json.bak";
constexpr const wchar_t kAppDataFolderName[] = L"NopeView";
// 并发（④-3）：互斥体名字按被锁文件的完整路径派生，命名空间用 Local。
// 这样 exe 目录与 %APPDATA% 两份配置各有一把锁，互不干扰。
constexpr const wchar_t kLockNamePrefix[] = L"Local\\NopeView.Settings.";
// 争锁最多等一秒：持锁方真要卡住（网络盘、被杀软栓住），关闭路径也不能跟着僵住。
constexpr DWORD kLockTimeoutMs = 1000;
// 写盘失败（改名被占用）与读盘失败（被占用）的重试节奏：
// 50 毫秒 × 3 次够摆平杀软扫描与编辑器短暂持有，又不至于把关闭拖长。
constexpr int kRetryAttempts = 3;
constexpr DWORD kRetryDelayMs = 50;

std::wstring JoinPath(const std::wstring& directory, const wchar_t* name)
{
    if (directory.empty())
    {
        return {};
    }
    std::wstring path = directory;
    if (path.back() != L'\\' && path.back() != L'/')
    {
        path.push_back(L'\\');
    }
    path += name;
    return path;
}

// 程序目录 = exe 所在目录（#0640）。不用当前工作目录：快捷方式/命令行启动时
// 工作目录可能落在 System32，配置会散落甚至落到别处。
std::wstring ExeDirectory()
{
    wchar_t path[1024] = {};
    const DWORD length = ::GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    if (length == 0 || length >= std::size(path))
    {
        return {};
    }
    std::wstring directory(path, length);
    const std::size_t slash = directory.find_last_of(L"\\/");
    if (slash == std::wstring::npos)
    {
        return {};
    }
    directory.resize(slash);
    return directory;
}

// 探测用的临时文件名带进程号（④-3 实现期修正）：多个实例同时启动时，共用一个
// settings.json.tmp 会互相踩——A 建完 B 也建（清空），A 删掉后 B 删失败，B 就误判
//「程序目录不可写」退到 %APPDATA%。名字唯一之后各探各的，互不影响。
std::wstring ProbeFileName()
{
    wchar_t name[64] = {};
    ::swprintf_s(name, 64, L"settings.json.probe%lu", ::GetCurrentProcessId());
    return name;
}

// 退路 = %APPDATA%\NopeView（#0641）。单独开一格，卸载时删目录即可清干净，
// 将来 plugins.json 也放这里（#0586）。
std::wstring RoamingDirectory()
{
    PWSTR base = nullptr;
    if (FAILED(::SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_DEFAULT, nullptr, &base)))
    {
        return {};
    }
    std::wstring directory(base);
    ::CoTaskMemFree(base);
    if (directory.empty())
    {
        return {};
    }
    directory = JoinPath(directory, kAppDataFolderName);
    ::CreateDirectoryW(directory.c_str(), nullptr);  // 已存在会失败，忽略
    return directory;
}

// 探测"这个目录能不能写文件"（#0642）：建一个临时文件再删。
// 注意只读属性（attrib +R）拦不住新建文件，只有真正建一次才知道。
bool CanCreateFile(const std::wstring& path)
{
    if (path.empty())
    {
        return false;
    }
    const HANDLE handle = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
    {
        return false;
    }
    ::CloseHandle(handle);
    return ::DeleteFileW(path.c_str()) != FALSE;
}

// 进程间互斥体（④-3）。名字由被锁文件的完整路径派生：同一份 settings.json 在
// 所有实例里得到同一个名字，两份不同的配置（exe 目录 / %APPDATA%）互不干扰。
// FNV-1a 64 位足够把路径压成短名——这里只需要"同名即同文件"，不需要抗攻击。
std::wstring LockNameFor(const std::wstring& path)
{
    unsigned long long hash = 1469598103934665603ull;
    for (const wchar_t ch : path)
    {
        hash ^= static_cast<unsigned long long>(ch);
        hash *= 1099511628211ull;
    }
    wchar_t digits[17] = {};
    ::swprintf_s(digits, 17, L"%016llx", hash);
    return std::wstring(kLockNamePrefix) + digits;
}

// 拿锁与放锁绑在一起：任何一条提前返回路径都不会漏放锁。
class MutexGuard
{
public:
    explicit MutexGuard(const std::wstring& name)
    {
        m_handle = ::CreateMutexW(nullptr, FALSE, name.c_str());
        if (m_handle == nullptr)
        {
            return;
        }
        const DWORD result = ::WaitForSingleObject(m_handle, kLockTimeoutMs);
        // WAIT_ABANDONED = 上一个持锁进程崩了，系统把锁交过来，照常可用。
        m_owned = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
    }

    ~MutexGuard()
    {
        if (m_handle != nullptr)
        {
            if (m_owned)
            {
                ::ReleaseMutex(m_handle);
            }
            ::CloseHandle(m_handle);
        }
    }

    MutexGuard(const MutexGuard&) = delete;
    MutexGuard& operator=(const MutexGuard&) = delete;

    bool Owned() const { return m_owned; }

private:
    HANDLE m_handle = nullptr;
    bool m_owned = false;
};

enum class ReadOutcome
{
    Ok,        // 读到内容
    Missing,   // 文件不存在 → 首次启动
    Failed,    // 存在但读不了（被占用/权限/I-O）→ 本次不写盘
    TooLarge,  // 尺寸离谱，不可能是我们的配置 → 按坏文件处理
};

ReadOutcome ReadFileBytes(const std::wstring& path, std::string& out)
{
    const HANDLE handle = ::CreateFileW(path.c_str(), GENERIC_READ,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
    {
        const DWORD error = ::GetLastError();
        return (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) ? ReadOutcome::Missing
                                                                              : ReadOutcome::Failed;
    }

    out.clear();
    LARGE_INTEGER size{};
    if (::GetFileSizeEx(handle, &size) == FALSE || size.QuadPart < 0)
    {
        ::CloseHandle(handle);
        return ReadOutcome::Failed;
    }
    if (static_cast<unsigned long long>(size.QuadPart) > kMaxFileBytes)
    {
        ::CloseHandle(handle);
        return ReadOutcome::TooLarge;
    }

    out.resize(static_cast<std::size_t>(size.QuadPart));
    std::size_t offset = 0;
    while (offset < out.size())
    {
        const DWORD chunk =
            static_cast<DWORD>(std::min<std::size_t>(out.size() - offset, 1u << 20));
        DWORD read = 0;
        if (::ReadFile(handle, out.data() + offset, chunk, &read, nullptr) == FALSE || read == 0)
        {
            ::CloseHandle(handle);
            return ReadOutcome::Failed;
        }
        offset += read;
    }
    ::CloseHandle(handle);
    return ReadOutcome::Ok;
}

bool WriteFileBytes(const std::wstring& path, std::string_view bytes)
{
    const HANDLE handle = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
    {
        return false;
    }
    bool ok = true;
    std::size_t offset = 0;
    while (offset < bytes.size())
    {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - offset, 1u << 20));
        DWORD written = 0;
        if (::WriteFile(handle, bytes.data() + offset, chunk, &written, nullptr) == FALSE ||
            written == 0)
        {
            ok = false;
            break;
        }
        offset += written;
    }
    // 先落盘再改名：否则断电后可能换上一个内容还在缓存里的空壳（#0643）。
    if (ok && ::FlushFileBuffers(handle) == FALSE)
    {
        ok = false;
    }
    ::CloseHandle(handle);
    return ok;
}

// 取（或新建）一个对象成员，保留它其中不属于本程序的键（#0636）。
Json::Value& ObjectMember(Json::Value& parent, std::string_view key)
{
    Json::Value* existing = parent.Find(key);
    if (existing != nullptr && existing->GetType() == Json::Type::Object)
    {
        return *existing;
    }
    return parent.Set(key, Json::Value::MakeObject());
}

// 缺字段按默认值补齐（#0483），但"有字段、值不对"就是坏文件（#0634）。
bool IsIntegerInRange(const Json::Value* value, double min, double max)
{
    if (value == nullptr)
    {
        return true;
    }
    if (value->GetType() != Json::Type::Number)
    {
        return false;
    }
    const double number = value->AsNumber();
    return number == std::floor(number) && number >= min && number <= max;
}

bool HasSupportedVersion(const Json::Value& root)
{
    const Json::Value* version = root.Find("version");
    if (version == nullptr)
    {
        return true;  // 无版本字段视为第 1 版（缺字段按默认值）
    }
    if (version->GetType() != Json::Type::Number)
    {
        return false;
    }
    return version->AsNumber() == static_cast<double>(kSchemaVersion);
}

// 类型与范围的合法性判定：只要"写了值但值不对"就是坏文件（#0634）。
// 缺字段在 ReadGeometry 里才降级（整块当无历史），两者是不同的事。
bool HasReadableFields(const Json::Value& root)
{
    const Json::Value* window = root.Find("window");
    if (window != nullptr)
    {
        if (window->GetType() != Json::Type::Object)
        {
            return false;
        }
        if (!IsIntegerInRange(window->Find("x"), -kCoordinateLimit, kCoordinateLimit))
        {
            return false;
        }
        if (!IsIntegerInRange(window->Find("y"), -kCoordinateLimit, kCoordinateLimit))
        {
            return false;
        }
        if (!IsIntegerInRange(window->Find("width"), 1.0, kCoordinateLimit))
        {
            return false;
        }
        if (!IsIntegerInRange(window->Find("height"), 1.0, kCoordinateLimit))
        {
            return false;
        }
    }

    const Json::Value* maximized = root.Find("maximized");
    if (maximized != nullptr && maximized->GetType() != Json::Type::Bool)
    {
        return false;
    }

    return IsIntegerInRange(root.Find("nextId"), static_cast<double>(kMinInstanceId),
                            static_cast<double>(kMaxInstanceId));
}

// window 四项齐全才算一份几何：缺任一项就整块当无历史，不逐项补默认。
// 能走到这里的树已过 HasReadableFields，类型与范围都合法，可以放心取。
bool ReadGeometry(const Json::Value& root, RECT& out)
{
    const Json::Value* window = root.Find("window");
    if (window == nullptr || window->GetType() != Json::Type::Object)
    {
        return false;
    }
    const Json::Value* x = window->Find("x");
    const Json::Value* y = window->Find("y");
    const Json::Value* width = window->Find("width");
    const Json::Value* height = window->Find("height");
    if (x == nullptr || y == nullptr || width == nullptr || height == nullptr)
    {
        return false;
    }
    const int left = static_cast<int>(x->AsNumber());
    const int top = static_cast<int>(y->AsNumber());
    const int sizeX = static_cast<int>(width->AsNumber());
    const int sizeY = static_cast<int>(height->AsNumber());
    out = RECT{left, top, left + sizeX, top + sizeY};
    return true;
}

// 下一个号：一直递增不复用（#0484），用尽后回绕到 1。不回绕的话写回 10000 会让
// 下次启动判成数值越界、整份作废（#0634）。
int NextInstanceIdAfter(int instanceId)
{
    if (instanceId < kMinInstanceId || instanceId >= kMaxInstanceId)
    {
        return kMinInstanceId;
    }
    return instanceId + 1;
}

// 读文件，遇到"存在但读不出来"重试三次（④-3）：并发下文件正被别的实例改名替换，
// 或杀软扫描持有句柄，都会瞬时失败；这种失败不该让整个实例一辈子不写盘。
ReadOutcome ReadFileBytesWithRetry(const std::wstring& path, std::string& out)
{
    ReadOutcome outcome = ReadFileBytes(path, out);
    for (int attempt = 1; attempt < kRetryAttempts && outcome == ReadOutcome::Failed; ++attempt)
    {
        ::Sleep(kRetryDelayMs);
        outcome = ReadFileBytes(path, out);
    }
    return outcome;
}

// 写盘之前重新读一遍磁盘（④-3 决策）：进锁之后拿到的才是"最新底稿"。
// 用启动时那份旧底稿写回去，会把别的实例期间推进的号倒退、把别人写的未知键抹掉。
// 返回 false = 这一次干脆不写：文件存在却读不出来（被占用/权限），宁可不动。
bool LoadLatestDraft(const std::wstring& path, const std::wstring& directory, Json::Value& draft)
{
    std::string text;
    const ReadOutcome outcome = ReadFileBytesWithRetry(path, text);
    if (outcome == ReadOutcome::Failed)
    {
        return false;
    }
    if (outcome == ReadOutcome::Missing)
    {
        draft = Json::Value::MakeObject();
        return true;
    }

    Json::Value parsed;
    const bool readable = outcome == ReadOutcome::Ok && Json::Parse(text, parsed) &&
                          parsed.GetType() == Json::Type::Object && HasSupportedVersion(parsed) &&
                          HasReadableFields(parsed);
    if (!readable)
    {
        // 与启动路径同一口径（#0469）：坏稿先留成 .bak，再当空底稿重建。
        ::MoveFileExW(path.c_str(), JoinPath(directory, kBackupFileName).c_str(),
                      MOVEFILE_REPLACE_EXISTING);
        draft = Json::Value::MakeObject();
        return true;
    }
    draft = std::move(parsed);
    return true;
}

// 原子写：临时文件 → 落盘 → 一步改名（#0482）。改名失败多因瞬时占用
//（杀软扫描、编辑器刚打开又关掉），隔 50 毫秒重试三次；仍不成则静默放弃（#0475）。
bool WriteAtomically(const std::wstring& directory, const std::wstring& path,
                     const std::string& bytes)
{
    const std::wstring tempPath = JoinPath(directory, kTempFileName);
    for (int attempt = 0; attempt < kRetryAttempts; ++attempt)
    {
        if (attempt > 0)
        {
            ::Sleep(kRetryDelayMs);
        }
        if (WriteFileBytes(tempPath, bytes) &&
            ::MoveFileExW(tempPath.c_str(), path.c_str(),
                          MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE)
        {
            return true;
        }
        ::DeleteFileW(tempPath.c_str());  // 别给下一个实例留个抢不走的临时文件
    }
    return false;
}
}  // namespace

void Store::Initialize()
{
    m_directory.clear();
    m_path.clear();
    m_saved = Saved{};
    m_usable = true;

    const std::wstring exeDirectory = ExeDirectory();
    const std::wstring probePath = JoinPath(exeDirectory, ProbeFileName().c_str());
    const bool exeDirectoryUsable = !exeDirectory.empty() && CanCreateFile(probePath);
    m_directory = exeDirectoryUsable ? exeDirectory : RoamingDirectory();
    if (m_directory.empty())
    {
        m_usable = false;  // 连用户目录都没有：本次运行不读也不写，程序照常可用
        return;
    }

    m_path = JoinPath(m_directory, kFileName);
    std::string text;
    const ReadOutcome outcome = ReadFileBytesWithRetry(m_path, text);
    if (outcome == ReadOutcome::Missing)
    {
        return;  // 首次启动：Saved 保持默认值
    }
    if (outcome == ReadOutcome::Failed)
    {
        // 存在但读不出来：宁可本次不写盘，也不覆盖看不懂的东西。
        m_usable = false;
        return;
    }

    Json::Value parsed;
    const bool readable = outcome == ReadOutcome::Ok && Json::Parse(text, parsed) &&
                          parsed.GetType() == Json::Type::Object && HasSupportedVersion(parsed) &&
                          HasReadableFields(parsed);
    if (!readable)
    {
        // #0469：坏文件先改名成 settings.json.bak，再按首次启动处理。
        ::MoveFileExW(m_path.c_str(), JoinPath(m_directory, kBackupFileName).c_str(),
                      MOVEFILE_REPLACE_EXISTING);
        return;
    }

    m_saved.m_hasGeometry = ReadGeometry(parsed, m_saved.m_restoreRect);
    const Json::Value* maximized = parsed.Find("maximized");
    m_saved.m_maximized = maximized == nullptr ? true : maximized->AsBool();
    const Json::Value* nextId = parsed.Find("nextId");
    m_saved.m_nextInstanceId =
        nextId == nullptr ? kMinInstanceId : static_cast<int>(nextId->AsNumber());
}

int Store::TakeInstanceId()
{
    if (!m_usable || m_directory.empty() || m_path.empty())
    {
        return m_saved.m_nextInstanceId;
    }

    // 读号与写回必须在一起（#0647）：两个实例同时启动时各自读到同一个号，
    // 只有在同一把锁里「读一个、立刻写下一个」才能保证拿到递增的号。
    const MutexGuard guard(LockNameFor(m_path));
    if (!guard.Owned())
    {
        // 一秒都抢不到锁：照常用读到的号（可能重号），不让程序启动被锁卡住。
        return m_saved.m_nextInstanceId;
    }

    Json::Value draft;
    if (!LoadLatestDraft(m_path, m_directory, draft))
    {
        return m_saved.m_nextInstanceId;
    }

    const Json::Value* nextId = draft.Find("nextId");
    const int instanceId =
        nextId == nullptr ? kMinInstanceId : static_cast<int>(nextId->AsNumber());

    draft.Set("version", Json::Value(static_cast<double>(kSchemaVersion)));
    // 号先进位再交给调用方：万一这次写盘之后进程立刻被杀，号已经被消耗掉，
    // 下一个实例不会拿到同一个（#0484 的单向递增）。
    draft.Set("nextId", Json::Value(static_cast<double>(NextInstanceIdAfter(instanceId))));
    WriteAtomically(m_directory, m_path, Json::Serialize(draft));  // 失败静默（#0475）
    return instanceId;
}

void Store::Write(const Placement& placement)
{
    if (!m_usable || m_directory.empty() || m_path.empty())
    {
        return;
    }

    const MutexGuard guard(LockNameFor(m_path));
    if (!guard.Owned())
    {
        return;  // 别的实例正在写：本次设置不存，也不去和它抢文件
    }

    // 进锁之后重新读一遍（④-3 决策）：底稿要最新，否则会把别人推进的号写回去、
    // 把别人写的未知键抹掉。
    Json::Value draft;
    if (!LoadLatestDraft(m_path, m_directory, draft))
    {
        return;  // 读不出来就不动它
    }

    draft.Set("version", Json::Value(static_cast<double>(kSchemaVersion)));
    Json::Value& window = ObjectMember(draft, "window");
    window.Set("x", Json::Value(static_cast<double>(placement.m_restoreRect.left)));
    window.Set("y", Json::Value(static_cast<double>(placement.m_restoreRect.top)));
    window.Set("width", Json::Value(static_cast<double>(placement.m_restoreRect.right -
                                                        placement.m_restoreRect.left)));
    window.Set("height", Json::Value(static_cast<double>(placement.m_restoreRect.bottom -
                                                        placement.m_restoreRect.top)));
    draft.Set("maximized", Json::Value(placement.m_maximized));
    // nextId 由启动占号推进，关闭时原样保留——这里再加一，会把别的实例已经推进的
    // 号写回去（A 拿 1、B 拿 2，B 先关把文件推到 3，A 再关又把 3 写回 2）。
    if (draft.Find("nextId") == nullptr)
    {
        draft.Set("nextId",
                  Json::Value(static_cast<double>(NextInstanceIdAfter(placement.m_instanceId))));
    }

    WriteAtomically(m_directory, m_path, Json::Serialize(draft));  // 失败静默（#0475）
}
}  // namespace NopeView::Settings
