// ④-1：settings.json 读写框架的实现。
// 这里只有路径、探测、读、写四件事；字段语义与恢复逻辑在 ④-2，并发写盘在 ④-3。
#include "settings.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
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
// ④-1 验收注入：强制"程序目录写不进去"，以便在可写目录里反复走退路分支。
// 与既有的 NOPEVIEW_TEST_* 一起在 ④-2 清理。
constexpr const wchar_t kTestUnwritableVar[] = L"NOPEVIEW_TEST_SETTINGS_UNWRITABLE";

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

bool IsUnwritableInjected()
{
    wchar_t value[8] = {};
    const DWORD length = ::GetEnvironmentVariableW(kTestUnwritableVar, value, 8);
    return length == 1 && value[0] == L'1';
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

// ④-1 不应用这些值，但仍逐项校验类型与范围：这样"手改坏一处就当坏文件"的
// 口径（#0634）在本阶段就能验，不必等 ④-2。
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
}  // namespace

void Store::Initialize()
{
    m_root = Json::Value::MakeObject();
    m_directory.clear();
    m_path.clear();
    m_needsFirstWrite = false;
    m_usable = true;

    const std::wstring exeDirectory = ExeDirectory();
    const std::wstring probePath = JoinPath(exeDirectory, kTempFileName);
    const bool exeDirectoryUsable =
        !exeDirectory.empty() && !IsUnwritableInjected() && CanCreateFile(probePath);
    m_directory = exeDirectoryUsable ? exeDirectory : RoamingDirectory();
    if (m_directory.empty())
    {
        m_usable = false;  // 连用户目录都没有：本次运行不读也不写，程序照常可用
        return;
    }

    m_path = JoinPath(m_directory, kFileName);
    std::string text;
    const ReadOutcome outcome = ReadFileBytes(m_path, text);
    if (outcome == ReadOutcome::Missing)
    {
        m_needsFirstWrite = true;
        return;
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
        m_root = Json::Value::MakeObject();
        m_needsFirstWrite = true;
        return;
    }
    m_root = std::move(parsed);
}

void Store::Write(const Placement& placement)
{
    if (!m_usable || m_directory.empty() || m_path.empty())
    {
        return;
    }

    m_root.Set("version", Json::Value(static_cast<double>(kSchemaVersion)));
    Json::Value& window = ObjectMember(m_root, "window");
    window.Set("x", Json::Value(static_cast<double>(placement.m_restoreRect.left)));
    window.Set("y", Json::Value(static_cast<double>(placement.m_restoreRect.top)));
    window.Set("width", Json::Value(static_cast<double>(placement.m_restoreRect.right -
                                                        placement.m_restoreRect.left)));
    window.Set("height", Json::Value(static_cast<double>(placement.m_restoreRect.bottom -
                                                        placement.m_restoreRect.top)));
    m_root.Set("maximized", Json::Value(placement.m_maximized));
    m_root.Set("nextId", Json::Value(static_cast<double>(placement.m_nextInstanceId)));

    const std::string bytes = Json::Serialize(m_root);
    const std::wstring tempPath = JoinPath(m_directory, kTempFileName);
    if (!WriteFileBytes(tempPath, bytes))
    {
        ::DeleteFileW(tempPath.c_str());
        return;
    }
    // 一步改名换上去：任何时刻磁盘上的 settings.json 要么是旧的完整版、
    // 要么是新的完整版，不存在半截（#0482）。
    if (::MoveFileExW(tempPath.c_str(), m_path.c_str(),
                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE)
    {
        ::DeleteFileW(tempPath.c_str());
    }
}
}  // namespace NopeView::Settings
