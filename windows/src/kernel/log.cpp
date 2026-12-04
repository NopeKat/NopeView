#include "log.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>

namespace nopeview::kernel::log
{
    namespace
    {

        constexpr const wchar_t kLogFileName[] = L"nopeview.log";

        struct State
        {
            std::mutex mutex;
            HANDLE file = INVALID_HANDLE_VALUE;
            std::wstring directory;
            std::wstring path;
            std::uint64_t max_file_bytes = 4ull * 1024 * 1024;
            unsigned max_file_count = 3;
            std::uint64_t written_bytes = 0;
            std::uint64_t sequence = 0;
            bool active = false;
            bool recorder_installed = false;
            PVOID vectored_handler = nullptr;
            LPTOP_LEVEL_EXCEPTION_FILTER previous_filter = nullptr;
            std::atomic_flag crash_writing = ATOMIC_FLAG_INIT;
        };

        State& GetState()
        {
            static State state;
            return state;
        }

        const char* LevelName(Level level)
        {
            switch (level)
            {
                case Level::kDebug:
                    return "debug";
                case Level::kInfo:
                    return "info";
                case Level::kWarn:
                    return "warn";
                case Level::kError:
                    return "error";
                case Level::kFatal:
                    return "fatal";
            }

            return "unknown";
        }

        void AppendEscaped(std::string& out, const char* text)
        {
            if (text == nullptr)
            {
                out += "null";
                return;
            }

            out += '"';
            const auto* cursor = reinterpret_cast<const unsigned char*>(text);
            for (; *cursor != 0; ++cursor)
            {
                const unsigned char value = *cursor;
                switch (value)
                {
                    case '"':
                        out += "\\\"";
                        break;
                    case '\\':
                        out += "\\\\";
                        break;
                    case '\b':
                        out += "\\b";
                        break;
                    case '\f':
                        out += "\\f";
                        break;
                    case '\n':
                        out += "\\n";
                        break;
                    case '\r':
                        out += "\\r";
                        break;
                    case '\t':
                        out += "\\t";
                        break;
                    default:
                        if (value < 0x20)
                        {
                            char escape[8] = {};
                            std::snprintf(escape, sizeof(escape), "\\u%04X", static_cast<unsigned>(value));
                            out += escape;
                        }
                        else
                        {
                            out += static_cast<char>(value);
                        }
                        break;
                }
            }
            out += '"';
        }

        std::string ToUtf8(const wchar_t* text)
        {
            if (text == nullptr || text[0] == L'\0')
            {
                return {};
            }

            const int length = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
            if (length <= 1)
            {
                return {};
            }

            std::string result(static_cast<std::size_t>(length), '\0');
            const int written = WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), length, nullptr, nullptr);
            if (written <= 1)
            {
                return {};
            }

            result.resize(static_cast<std::size_t>(written - 1));
            return result;
        }

        void AppendTimestamp(std::string& out)
        {
            SYSTEMTIME utc{};
            GetSystemTime(&utc);

            char buffer[40] = {};
            std::snprintf(buffer, sizeof(buffer), "\"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ\"", utc.wYear, utc.wMonth,
                          utc.wDay, utc.wHour, utc.wMinute, utc.wSecond, utc.wMilliseconds);
            out += buffer;
        }

        std::wstring IndexedPath(const std::wstring& path, unsigned index)
        {
            return path + L"." + std::to_wstring(index);
        }

        bool EnsureDirectory(const std::wstring& path)
        {
            /* Create every missing component; existing ones, including the drive root,
             * are detected first because CreateDirectoryW on "C:\" reports access denied. */
            for (std::size_t index = 3; index <= path.size(); ++index)
            {
                const bool boundary = (path[index - 1] == L'\\') || (index == path.size());
                if (!boundary)
                {
                    continue;
                }

                const std::wstring partial = path.substr(0, index);
                const DWORD attributes = GetFileAttributesW(partial.c_str());
                if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
                {
                    continue;
                }

                if (CreateDirectoryW(partial.c_str(), nullptr) == FALSE && GetLastError() != ERROR_ALREADY_EXISTS)
                {
                    return false;
                }
            }

            return true;
        }

        bool OpenLocked(State& state)
        {
            state.file = CreateFileW(state.path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                     OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (state.file == INVALID_HANDLE_VALUE)
            {
                return false;
            }

            LARGE_INTEGER size{};
            if (GetFileSizeEx(state.file, &size) != FALSE)
            {
                state.written_bytes = static_cast<std::uint64_t>(size.QuadPart);
            }
            else
            {
                state.written_bytes = 0;
            }

            return true;
        }

        void RotateLocked(State& state)
        {
            if (state.file != INVALID_HANDLE_VALUE)
            {
                CloseHandle(state.file);
                state.file = INVALID_HANDLE_VALUE;
            }

            const unsigned file_count = (state.max_file_count < 2) ? 2 : state.max_file_count;
            for (unsigned index = file_count - 1; index >= 2; --index)
            {
                const std::wstring from = IndexedPath(state.path, index - 1);
                const std::wstring to = IndexedPath(state.path, index);
                MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING);
            }

            MoveFileExW(state.path.c_str(), IndexedPath(state.path, 1).c_str(), MOVEFILE_REPLACE_EXISTING);
            state.written_bytes = 0;
        }

        bool WriteLineLocked(State& state, const std::string& line)
        {
            if (state.file == INVALID_HANDLE_VALUE && !OpenLocked(state))
            {
                return false;
            }

            const auto size = static_cast<std::uint64_t>(line.size());
            if (state.max_file_bytes > 0 && state.written_bytes > 0 &&
                state.written_bytes + size > state.max_file_bytes)
            {
                RotateLocked(state);
                if (!OpenLocked(state))
                {
                    return false;
                }
            }

            DWORD written = 0;
            if (WriteFile(state.file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr) == FALSE)
            {
                return false;
            }

            state.written_bytes += written;
            return true;
        }

        /*
         * Crash path: no allocation, no std::string, best effort only. The record is
         * dropped when another thread already holds the log lock.
         */
        void WriteCrashRecord(const char* reason, unsigned long exception_code, const void* address)
        {
            State& state = GetState();
            if (!state.active)
            {
                return;
            }

            if (state.crash_writing.test_and_set())
            {
                return;
            }

            if (!state.mutex.try_lock())
            {
                state.crash_writing.clear();
                return;
            }

            if (state.file != INVALID_HANDLE_VALUE)
            {
                SYSTEMTIME utc{};
                GetSystemTime(&utc);

                char buffer[512] = {};
                std::snprintf(buffer, sizeof(buffer),
                              "{\"ts\":\"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ\",\"level\":\"fatal\","
                              "\"event\":\"crash.recorded\",\"reason\":\"%s\",\"exception_code\":\"0x%08lX\","
                              "\"exception_address\":\"0x%llX\",\"pid\":%lu,\"tid\":%lu}\n",
                              static_cast<unsigned>(utc.wYear), static_cast<unsigned>(utc.wMonth),
                              static_cast<unsigned>(utc.wDay), static_cast<unsigned>(utc.wHour),
                              static_cast<unsigned>(utc.wMinute), static_cast<unsigned>(utc.wSecond),
                              static_cast<unsigned>(utc.wMilliseconds), reason, exception_code,
                              static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(address)),
                              static_cast<unsigned long>(GetCurrentProcessId()),
                              static_cast<unsigned long>(GetCurrentThreadId()));

                DWORD written = 0;
                WriteFile(state.file, buffer, static_cast<DWORD>(std::strlen(buffer)), &written, nullptr);
                FlushFileBuffers(state.file);
            }

            state.mutex.unlock();
            state.crash_writing.clear();
        }

        LONG WINAPI UnhandledFilter(EXCEPTION_POINTERS* info)
        {
            unsigned long code = 0;
            const void* address = nullptr;
            if (info != nullptr && info->ExceptionRecord != nullptr)
            {
                code = info->ExceptionRecord->ExceptionCode;
                address = info->ExceptionRecord->ExceptionAddress;
            }

            WriteCrashRecord("unhandled_exception", code, address);
            return EXCEPTION_EXECUTE_HANDLER;
        }

        LONG CALLBACK VectoredHandler(EXCEPTION_POINTERS* info)
        {
            if (info != nullptr && info->ExceptionRecord != nullptr &&
                info->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
            {
                static thread_local bool recorded = false;
                if (!recorded)
                {
                    recorded = true;
                    WriteCrashRecord("first_chance_access_violation", info->ExceptionRecord->ExceptionCode,
                                     info->ExceptionRecord->ExceptionAddress);
                }
            }

            return EXCEPTION_CONTINUE_SEARCH;
        }

    } // namespace

    Fields& Fields::String(const char* key, const char* value)
    {
        if (!text_.empty())
        {
            text_ += ',';
        }

        AppendEscaped(text_, key);
        text_ += ':';
        AppendEscaped(text_, value);
        return *this;
    }

    Fields& Fields::WideString(const char* key, const wchar_t* value)
    {
        const std::string utf8 = ToUtf8(value);
        return String(key, utf8.c_str());
    }

    Fields& Fields::Integer(const char* key, std::int64_t value)
    {
        if (!text_.empty())
        {
            text_ += ',';
        }

        AppendEscaped(text_, key);
        text_ += ':';
        text_ += std::to_string(value);
        return *this;
    }

    Fields& Fields::Boolean(const char* key, bool value)
    {
        if (!text_.empty())
        {
            text_ += ',';
        }

        AppendEscaped(text_, key);
        text_ += ':';
        text_ += (value ? "true" : "false");
        return *this;
    }

    bool Initialize(const Options& options)
    {
        State& state = GetState();
        std::lock_guard<std::mutex> guard(state.mutex);

        if (state.active)
        {
            return true;
        }

        if (options.directory.empty())
        {
            return false;
        }

        if (!EnsureDirectory(options.directory))
        {
            return false;
        }

        state.directory = options.directory;
        state.path = options.directory + L"\\" + kLogFileName;
        state.max_file_bytes = options.max_file_bytes;
        state.max_file_count = (options.max_file_count < 2) ? 2 : options.max_file_count;

        if (!OpenLocked(state))
        {
            state.path.clear();
            return false;
        }

        state.active = true;
        return true;
    }

    void Shutdown()
    {
        State& state = GetState();
        std::lock_guard<std::mutex> guard(state.mutex);

        if (state.file != INVALID_HANDLE_VALUE)
        {
            FlushFileBuffers(state.file);
            CloseHandle(state.file);
            state.file = INVALID_HANDLE_VALUE;
        }

        state.active = false;
        state.written_bytes = 0;
        state.path.clear();
    }

    void Write(Level level, const char* event, const Fields& fields)
    {
        State& state = GetState();
        std::lock_guard<std::mutex> guard(state.mutex);

        if (!state.active)
        {
            return;
        }

        std::string line;
        line.reserve(256 + fields.Text().size());
        line += "{\"ts\":";
        AppendTimestamp(line);
        line += ",\"level\":\"";
        line += LevelName(level);
        line += "\",\"event\":";
        AppendEscaped(line, event);
        line += ",\"pid\":";
        line += std::to_string(GetCurrentProcessId());
        line += ",\"tid\":";
        line += std::to_string(GetCurrentThreadId());
        line += ",\"seq\":";
        line += std::to_string(++state.sequence);

        if (!fields.Text().empty())
        {
            line += ',';
            line += fields.Text();
        }

        line += "}\n";
        WriteLineLocked(state, line);
    }

    void Write(Level level, const char* event)
    {
        Write(level, event, Fields{});
    }

    void InstallCrashRecorder()
    {
        State& state = GetState();
        std::lock_guard<std::mutex> guard(state.mutex);

        if (state.recorder_installed)
        {
            return;
        }

        state.vectored_handler = AddVectoredExceptionHandler(1, VectoredHandler);
        state.previous_filter = SetUnhandledExceptionFilter(UnhandledFilter);
        state.recorder_installed = true;
    }

    void UninstallCrashRecorder()
    {
        State& state = GetState();
        std::lock_guard<std::mutex> guard(state.mutex);

        if (!state.recorder_installed)
        {
            return;
        }

        if (state.vectored_handler != nullptr)
        {
            RemoveVectoredExceptionHandler(state.vectored_handler);
            state.vectored_handler = nullptr;
        }

        SetUnhandledExceptionFilter(state.previous_filter);
        state.previous_filter = nullptr;
        state.recorder_installed = false;
    }

} // namespace nopeview::kernel::log
