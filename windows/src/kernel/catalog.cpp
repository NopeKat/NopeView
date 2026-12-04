#include "catalog.h"

#include "decode.h"
#include "log.h"
#include "task.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <iterator>
#include <new>
#include <utility>

/*
 * Directory scan, watcher and thumbnail cache. Scanning is synchronous so the
 * shell can paint the list immediately (#0113); thumbnails run on the shared low
 * priority pool and land in the memory cache first and on disk second (#0014).
 */

namespace nopeview::kernel
{

    /* The watcher thread body; returns when the stop event is signalled. */
    struct Watch
    {
        std::thread thread;
        HANDLE stop_event = nullptr;
        std::wstring directory;
        std::shared_ptr<EventQueue> queue;
        std::uint64_t request_id = 0;

        ~Watch()
        {
            if (thread.joinable())
            {
                thread.join();
            }

            if (stop_event != nullptr)
            {
                CloseHandle(stop_event);
            }
        }

        void Run()
        {
            const HANDLE directory_handle = CreateFileW(
                directory.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
            if (directory_handle == INVALID_HANDLE_VALUE)
            {
                return;
            }

            const HANDLE io_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (io_event == nullptr)
            {
                CloseHandle(directory_handle);
                return;
            }

            std::vector<std::uint8_t> buffer(64u * 1024u);
            constexpr DWORD kFilters = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                       FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE;

            for (;;)
            {
                ResetEvent(io_event);

                OVERLAPPED overlapped{};
                overlapped.hEvent = io_event;
                const BOOL started =
                    ReadDirectoryChangesW(directory_handle, buffer.data(), static_cast<DWORD>(buffer.size()), TRUE,
                                          kFilters, nullptr, &overlapped, nullptr);
                if (started == FALSE)
                {
                    break;
                }

                const HANDLE waits[2] = {stop_event, io_event};
                const DWORD wait = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (wait == WAIT_OBJECT_0)
                {
                    CancelIoEx(directory_handle, &overlapped);
                    break;
                }

                if (wait != WAIT_OBJECT_0 + 1)
                {
                    break;
                }

                DWORD transferred = 0;
                if (GetOverlappedResult(directory_handle, &overlapped, &transferred, FALSE) == FALSE)
                {
                    break;
                }

                if (transferred > 0 && queue != nullptr)
                {
                    nopeview_event_t event{};
                    event.type = NOPEVIEW_EVENT_CATALOG_CHANGED;
                    event.request_id = request_id;
                    event.result = NOPEVIEW_OK;
                    queue->Push(event);
                }
            }

            CloseHandle(io_event);
            CloseHandle(directory_handle);
        }
    };

    namespace
    {

        constexpr std::uint64_t kFnvOffset = 1469598103934665603ull;
        constexpr std::uint64_t kFnvPrime = 1099511628211ull;
        constexpr std::uint32_t kDefaultThumbnailSize = 128;
        constexpr std::uint64_t kMaxMemoryCache = 256ull * 1024ull * 1024ull;
        constexpr std::uint64_t kMinMemoryCache = 32ull * 1024ull * 1024ull;
        constexpr std::uint64_t kDefaultDiskCache = 256ull * 1024ull * 1024ull;
        constexpr std::uint32_t kMaxThumbnailSize = 1024;

        std::wstring ToLower(std::wstring text)
        {
            for (wchar_t& character : text)
            {
                if (character >= L'A' && character <= L'Z')
                {
                    character = static_cast<wchar_t>(character - L'A' + L'a');
                }
            }

            return text;
        }

        std::wstring JoinPath(const std::wstring& directory, const wchar_t* name)
        {
            std::wstring path = directory;
            if (!path.empty() && path.back() != L'\\' && path.back() != L'/')
            {
                path.push_back(L'\\');
            }

            path += name;
            return path;
        }

        bool IsDirectory(const std::wstring& path)
        {
            const DWORD attributes = GetFileAttributesW(path.c_str());
            return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        }

        std::wstring NormalizeDirectory(const std::wstring& path)
        {
            if (path.empty())
            {
                return {};
            }

            const DWORD required = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
            if (required == 0)
            {
                return {};
            }

            std::vector<wchar_t> buffer(static_cast<std::size_t>(required) + 1, L'\0');
            const DWORD length =
                GetFullPathNameW(path.c_str(), static_cast<DWORD>(buffer.size()), buffer.data(), nullptr);
            if (length == 0 || length >= buffer.size())
            {
                return {};
            }

            std::wstring normalized(buffer.data(), length);
            while (normalized.size() > 3 && (normalized.back() == L'\\' || normalized.back() == L'/'))
            {
                normalized.pop_back();
            }

            return normalized;
        }

        std::wstring ParentDirectory(const std::wstring& path)
        {
            const std::size_t separator = path.find_last_of(L"\\/");
            if (separator == std::wstring::npos)
            {
                return {};
            }

            if (separator == 2 && path.size() > 2 && path[1] == L':')
            {
                return path.substr(0, 3);
            }

            return path.substr(0, separator);
        }

        std::uint64_t ThumbnailIdFor(const CatalogEntry& entry, const std::uint32_t max_size)
        {
            wchar_t tail[64] = {};
            std::swprintf(tail, std::size(tail), L"|%llu|%u|%u", static_cast<unsigned long long>(entry.modified_time),
                          max_size,
                          entry.file_size > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<std::uint32_t>(entry.file_size));

            const std::wstring key = ToLower(entry.path) + tail;
            std::uint64_t hash = kFnvOffset;
            for (const wchar_t character : key)
            {
                hash ^= static_cast<std::uint64_t>(character);
                hash *= kFnvPrime;
            }

            return hash;
        }

        bool SniffImageHeader(const std::wstring& path, nopeview_image_format_t* out_format)
        {
            HANDLE file =
                CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
            {
                return false;
            }

            std::uint8_t header[32] = {};
            DWORD read = 0;
            const BOOL ok = ReadFile(file, header, static_cast<DWORD>(std::size(header)), &read, nullptr);
            CloseHandle(file);

            if (ok == FALSE || read == 0)
            {
                return false;
            }

            *out_format = FormatFromHeader(header, read);
            return *out_format != NOPEVIEW_FORMAT_UNKNOWN;
        }

        /* One scan of one directory tree; no locks, the caller assigns the result. */
        void CollectEntries(const std::wstring& root,
                            const nopeview_catalog_options_t& options,
                            const std::unordered_set<std::wstring>& broken,
                            std::vector<CatalogEntry>* out_entries)
        {
            std::vector<std::wstring> pending;
            pending.push_back(root);

            while (!pending.empty())
            {
                const std::wstring directory = pending.back();
                pending.pop_back();

                const std::wstring pattern = JoinPath(directory, L"*");
                WIN32_FIND_DATAW data{};
                HANDLE find = FindFirstFileW(pattern.c_str(), &data);
                if (find == INVALID_HANDLE_VALUE)
                {
                    continue;
                }

                do
                {
                    const wchar_t* name = data.cFileName;
                    if (std::wcscmp(name, L".") == 0 || std::wcscmp(name, L"..") == 0)
                    {
                        continue;
                    }

                    const bool hidden = (data.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0;
                    const bool reparse = (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;

                    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
                    {
                        /* Directory symlinks are never expanded, which stops loops (#0112). */
                        if (options.scope == NOPEVIEW_CATALOG_RECURSIVE && !reparse && (!hidden || options.show_hidden))
                        {
                            pending.push_back(JoinPath(directory, name));
                        }
                        continue;
                    }

                    if (hidden && options.show_hidden == 0)
                    {
                        continue;
                    }

                    const std::wstring full_path = JoinPath(directory, name);
                    std::wstring image_path = full_path;
                    std::wstring resolved;
                    if (ResolveFileLink(full_path, &resolved) && resolved != full_path)
                    {
                        if (IsDirectory(resolved))
                        {
                            continue;
                        }

                        image_path = resolved;
                    }

                    nopeview_image_format_t format = FormatFromExtension(image_path.c_str());
                    if (format == NOPEVIEW_FORMAT_UNKNOWN && !SniffImageHeader(image_path, &format))
                    {
                        continue;
                    }

                    CatalogEntry entry;
                    entry.name = name;
                    entry.path = full_path;
                    entry.format = static_cast<std::int32_t>(format);
                    entry.flags = hidden ? NOPEVIEW_CATALOG_ENTRY_HIDDEN : 0u;

                    WIN32_FILE_ATTRIBUTE_DATA attributes{};
                    if (image_path != full_path &&
                        GetFileAttributesExW(image_path.c_str(), GetFileExInfoStandard, &attributes) != FALSE)
                    {
                        entry.file_size =
                            (static_cast<std::uint64_t>(attributes.nFileSizeHigh) << 32) | attributes.nFileSizeLow;
                        entry.modified_time =
                            (static_cast<std::uint64_t>(attributes.ftLastWriteTime.dwHighDateTime) << 32) |
                            attributes.ftLastWriteTime.dwLowDateTime;
                        entry.flags |= NOPEVIEW_CATALOG_ENTRY_LINK;
                    }
                    else
                    {
                        entry.file_size = (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
                        entry.modified_time = (static_cast<std::uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) |
                                              data.ftLastWriteTime.dwLowDateTime;
                    }

                    if (broken.find(ToLower(full_path)) != broken.end())
                    {
                        entry.flags |= NOPEVIEW_CATALOG_ENTRY_BROKEN;
                    }

                    out_entries->push_back(std::move(entry));
                } while (FindNextFileW(find, &data) != FALSE);

                FindClose(find);
            }
        }

        bool EntryLess(const CatalogEntry& left, const CatalogEntry& right, const std::int32_t sort)
        {
            if (sort == NOPEVIEW_CATALOG_SORT_TIME && left.modified_time != right.modified_time)
            {
                return left.modified_time > right.modified_time;
            }

            if (sort == NOPEVIEW_CATALOG_SORT_SIZE && left.file_size != right.file_size)
            {
                return left.file_size > right.file_size;
            }

            const int folded = _wcsicmp(left.name.c_str(), right.name.c_str());
            if (folded != 0)
            {
                return folded < 0;
            }

            return std::wcscmp(left.name.c_str(), right.name.c_str()) < 0;
        }

        nopeview_result_t CopyString(const std::wstring& text,
                                     wchar_t* buffer,
                                     const std::size_t capacity,
                                     std::size_t* out_length)
        {
            if (buffer == nullptr || capacity == 0 || out_length == nullptr)
            {
                RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT, L"catalog: the string buffer is invalid");
                return NOPEVIEW_ERR_INVALID_ARGUMENT;
            }

            *out_length = text.size();
            if (text.size() + 1 > capacity)
            {
                buffer[0] = L'\0';
                RecordError(NOPEVIEW_ERR_BUFFER_TOO_SMALL, L"catalog: the string buffer is too small");
                return NOPEVIEW_ERR_BUFFER_TOO_SMALL;
            }

            std::copy(text.begin(), text.end(), buffer);
            buffer[text.size()] = L'\0';
            return NOPEVIEW_OK;
        }

        std::uint64_t PhysicalMemory()
        {
            MEMORYSTATUSEX status{};
            status.dwLength = sizeof(status);
            if (GlobalMemoryStatusEx(&status) == FALSE)
            {
                return 0;
            }

            return status.ullTotalPhys;
        }

        std::uint64_t DefaultMemoryLimit()
        {
            const std::uint64_t total = PhysicalMemory();
            if (total == 0)
            {
                return kMinMemoryCache;
            }

            return std::clamp<std::uint64_t>(total / 32ull, kMinMemoryCache, kMaxMemoryCache);
        }

        std::wstring CacheDirectory()
        {
            constexpr DWORD kBufferLength = 1024;
            wchar_t buffer[kBufferLength] = {};
            DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, kBufferLength);
            if (length == 0 || length >= kBufferLength)
            {
                length = GetEnvironmentVariableW(L"TEMP", buffer, kBufferLength);
            }

            if (length == 0 || length >= kBufferLength)
            {
                return {};
            }

            return std::wstring(buffer, length) + L"\\NopeView\\cache\\thumbnails";
        }

        void EnsureDirectory(const std::wstring& path)
        {
            if (path.empty())
            {
                return;
            }

            std::wstring partial;
            for (std::size_t index = 0; index < path.size(); ++index)
            {
                partial.push_back(path[index]);
                const bool separator = path[index] == L'\\' || path[index] == L'/';
                if (separator && partial.size() > 3)
                {
                    CreateDirectoryW(partial.c_str(), nullptr);
                }
            }

            CreateDirectoryW(path.c_str(), nullptr);
        }

        bool GetFileSizeOnDisk(const std::wstring& path, std::uint64_t* out_size)
        {
            WIN32_FILE_ATTRIBUTE_DATA attributes{};
            if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attributes) == FALSE)
            {
                return false;
            }

            *out_size = (static_cast<std::uint64_t>(attributes.nFileSizeHigh) << 32) | attributes.nFileSizeLow;
            return true;
        }

        struct DiskHeader
        {
            std::uint32_t magic;
            std::uint16_t version;
            std::uint16_t reserved;
            std::uint32_t width;
            std::uint32_t height;
            std::uint32_t stride;
            std::uint32_t bytes;
        };

        static_assert(sizeof(DiskHeader) == 24, "the disk thumbnail header must stay packed");

        constexpr std::uint32_t kDiskMagic = 0x4854564EU; /* "NVTH" */
        constexpr std::uint16_t kDiskVersion = 1;

        std::wstring DiskPath(const CatalogState& state, const std::uint64_t id)
        {
            wchar_t name[32] = {};
            std::swprintf(name, std::size(name), L"%016llx.nvth", static_cast<unsigned long long>(id));
            return JoinPath(state.disk_directory, name);
        }

        void MeasureDiskCache(CatalogState& state)
        {
            if (state.disk_measured || state.disk_directory.empty())
            {
                return;
            }

            state.disk_measured = true;
            state.disk_bytes = 0;

            const std::wstring pattern = JoinPath(state.disk_directory, L"*.nvth");
            WIN32_FIND_DATAW data{};
            HANDLE find = FindFirstFileW(pattern.c_str(), &data);
            if (find == INVALID_HANDLE_VALUE)
            {
                return;
            }

            do
            {
                state.disk_bytes += (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
            } while (FindNextFileW(find, &data) != FALSE);

            FindClose(find);
        }

        void EvictDiskCache(CatalogState& state)
        {
            if (state.disk_directory.empty() || state.disk_bytes <= state.disk_limit)
            {
                return;
            }

            struct Candidate
            {
                std::wstring path;
                FILETIME written{};
                std::uint64_t bytes = 0;
            };

            std::vector<Candidate> candidates;
            const std::wstring pattern = JoinPath(state.disk_directory, L"*.nvth");
            WIN32_FIND_DATAW data{};
            HANDLE find = FindFirstFileW(pattern.c_str(), &data);
            if (find == INVALID_HANDLE_VALUE)
            {
                return;
            }

            do
            {
                Candidate candidate;
                candidate.path = JoinPath(state.disk_directory, data.cFileName);
                candidate.written = data.ftLastWriteTime;
                candidate.bytes = (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
                candidates.push_back(std::move(candidate));
            } while (FindNextFileW(find, &data) != FALSE);

            FindClose(find);

            std::sort(candidates.begin(), candidates.end(),
                      [](const Candidate& left, const Candidate& right)
                      {
                          return CompareFileTime(&left.written, &right.written) < 0;
                      });

            const std::uint64_t target = state.disk_limit * 4ull / 5ull;
            for (const Candidate& candidate : candidates)
            {
                if (state.disk_bytes <= target)
                {
                    break;
                }

                if (DeleteFileW(candidate.path.c_str()) != FALSE)
                {
                    state.disk_bytes = state.disk_bytes > candidate.bytes ? state.disk_bytes - candidate.bytes : 0;
                }
            }
        }

        bool LoadDiskThumbnail(CatalogState& state, const std::uint64_t id, Thumbnail* out_thumbnail)
        {
            const std::wstring path = DiskPath(state, id);
            HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
            {
                return false;
            }

            DiskHeader header{};
            DWORD read = 0;
            bool ok = ReadFile(file, &header, sizeof(header), &read, nullptr) != FALSE && read == sizeof(header) &&
                      header.magic == kDiskMagic && header.version == kDiskVersion && header.width > 0 &&
                      header.height > 0 && header.stride >= header.width * 4u;

            if (ok)
            {
                const std::uint64_t maximum_bytes = static_cast<std::uint64_t>(header.width) * header.height * 4ull;
                ok = header.bytes <= 64ull * 1024ull * 1024ull &&
                     static_cast<std::uint64_t>(header.bytes) <= maximum_bytes;
            }

            std::vector<std::uint8_t> pixels;
            if (ok)
            {
                pixels.resize(header.bytes);
                read = 0;
                ok = ReadFile(file, pixels.data(), header.bytes, &read, nullptr) != FALSE && read == header.bytes;
            }

            CloseHandle(file);

            if (!ok)
            {
                return false;
            }

            out_thumbnail->width = header.width;
            out_thumbnail->height = header.height;
            out_thumbnail->stride = header.stride;
            out_thumbnail->pixels = std::move(pixels);
            return true;
        }

        void SaveDiskThumbnail(CatalogState& state, const std::uint64_t id, const Thumbnail& thumbnail)
        {
            if (state.disk_directory.empty() || thumbnail.pixels.empty())
            {
                return;
            }

            EnsureDirectory(state.disk_directory);

            const std::wstring path = DiskPath(state, id);
            const std::wstring temporary = path + L".tmp";

            HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
            {
                return;
            }

            DiskHeader header{};
            header.magic = kDiskMagic;
            header.version = kDiskVersion;
            header.width = thumbnail.width;
            header.height = thumbnail.height;
            header.stride = thumbnail.stride;
            header.bytes = static_cast<std::uint32_t>(thumbnail.pixels.size());

            DWORD written = 0;
            bool ok = WriteFile(file, &header, sizeof(header), &written, nullptr) != FALSE && written == sizeof(header);
            if (ok)
            {
                written = 0;
                ok = WriteFile(file, thumbnail.pixels.data(), header.bytes, &written, nullptr) != FALSE &&
                     written == header.bytes;
            }

            CloseHandle(file);

            if (!ok)
            {
                DeleteFileW(temporary.c_str());
                return;
            }

            if (MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) == FALSE)
            {
                DeleteFileW(temporary.c_str());
                return;
            }

            std::uint64_t size = 0;
            if (GetFileSizeOnDisk(path, &size))
            {
                state.disk_bytes += size;
                EvictDiskCache(state);
            }
        }

        std::shared_ptr<Thumbnail> GetMemoryThumbnail(CatalogState& state, const std::uint64_t id)
        {
            const std::lock_guard<std::mutex> lock(state.cache_mutex);
            const auto entry = state.memory_cache.find(id);
            if (entry == state.memory_cache.end())
            {
                return nullptr;
            }

            state.lru.remove(id);
            state.lru.push_front(id);
            return entry->second;
        }

        void PutMemoryThumbnail(CatalogState& state, const std::uint64_t id, std::shared_ptr<Thumbnail> thumbnail)
        {
            const std::lock_guard<std::mutex> lock(state.cache_mutex);

            const auto existing = state.memory_cache.find(id);
            if (existing != state.memory_cache.end())
            {
                state.memory_bytes = state.memory_bytes > existing->second->pixels.size()
                                         ? state.memory_bytes - existing->second->pixels.size()
                                         : 0;
                state.memory_cache.erase(existing);
                state.lru.remove(id);
            }

            state.memory_cache[id] = std::move(thumbnail);
            state.lru.push_front(id);
            state.memory_bytes += state.memory_cache[id]->pixels.size();

            while (state.memory_bytes > state.memory_limit && !state.lru.empty())
            {
                const std::uint64_t victim = state.lru.back();
                state.lru.pop_back();
                const auto entry = state.memory_cache.find(victim);
                if (entry != state.memory_cache.end())
                {
                    state.memory_bytes = state.memory_bytes > entry->second->pixels.size()
                                             ? state.memory_bytes - entry->second->pixels.size()
                                             : 0;
                    state.memory_cache.erase(entry);
                }
            }
        }

        void MarkBroken(CatalogState& state, const std::wstring& path, const bool broken)
        {
            const std::lock_guard<std::mutex> lock(state.broken_mutex);
            if (broken)
            {
                state.broken.insert(ToLower(path));
            }
            else
            {
                state.broken.erase(ToLower(path));
            }
        }

        void PushThumbnailEvent(const std::shared_ptr<EventQueue>& queue,
                                const std::uint64_t request_id,
                                const std::uint64_t item_id,
                                const std::uint32_t item_index,
                                const nopeview_result_t result,
                                const std::uint32_t width,
                                const std::uint32_t height,
                                const std::int32_t format)
        {
            if (queue == nullptr)
            {
                return;
            }

            nopeview_event_t event{};
            event.type = result == NOPEVIEW_OK ? NOPEVIEW_EVENT_CATALOG_THUMBNAIL_READY
                                               : NOPEVIEW_EVENT_CATALOG_THUMBNAIL_FAILED;
            event.request_id = request_id;
            event.result = result;
            event.item_id = item_id;
            event.item_index = item_index;
            event.width = width;
            event.height = height;
            event.format = format;
            queue->Push(event);
        }

        nopeview_result_t Rescan(CatalogState& state, const std::wstring& directory)
        {
            if (directory.empty() || !IsDirectory(directory))
            {
                RecordError(NOPEVIEW_ERR_NOT_FOUND, L"catalog: the directory does not exist");
                return NOPEVIEW_ERR_NOT_FOUND;
            }

            nopeview_catalog_options_t options{};
            {
                const std::lock_guard<std::mutex> lock(state.mutex);
                options = state.options;
            }

            std::unordered_set<std::wstring> broken;
            {
                const std::lock_guard<std::mutex> lock(state.broken_mutex);
                broken = state.broken;
            }

            std::vector<CatalogEntry> entries;
            CollectEntries(directory, options, broken, &entries);
            const std::size_t entry_count = entries.size();

            std::stable_sort(entries.begin(), entries.end(),
                             [&options](const CatalogEntry& left, const CatalogEntry& right)
                             {
                                 return EntryLess(left, right, options.sort);
                             });

            {
                const std::lock_guard<std::mutex> lock(state.mutex);
                state.directory = directory;
                state.entries = std::move(entries);
                ++state.generation;
            }

            log::Fields fields;
            fields.WideString("directory", directory.c_str());
            fields.Integer("entries", static_cast<std::int64_t>(entry_count));
            fields.Integer("scope", options.scope);
            fields.Integer("sort", options.sort);
            log::Write(log::Level::kInfo, "catalog.scan", fields);
            return NOPEVIEW_OK;
        }

        /* Wakes the watcher and joins its thread; caller holds watch_mutex. */
        void StopWatchLocked(CatalogState& state)
        {
            Watch* watch = state.watch;
            state.watch = nullptr;
            if (watch == nullptr)
            {
                return;
            }

            if (watch->stop_event != nullptr)
            {
                SetEvent(watch->stop_event);
            }

            if (watch->thread.joinable())
            {
                watch->thread.join();
            }

            delete watch;
        }

    } // namespace

    CatalogState::~CatalogState()
    {
        {
            const std::lock_guard<std::mutex> lock(watch_mutex);
            StopWatchLocked(*this);
        }
    }

} // namespace nopeview::kernel

namespace
{

    bool IsLiveCatalog(const nopeview_catalog_t catalog)
    {
        return catalog != nullptr && catalog->magic == nopeview::kernel::kCatalogMagic && catalog->state != nullptr;
    }

    nopeview_result_t RejectCatalog(const wchar_t* message)
    {
        nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT, message);
        return NOPEVIEW_ERR_INVALID_ARGUMENT;
    }

} // namespace

extern "C"
{
    nopeview_result_t NOPEVIEW_CALL nopeview_catalog_create(nopeview_runtime_t runtime, nopeview_catalog_t* out_catalog)
    {
        if (runtime == nullptr || runtime->magic != nopeview::kernel::kRuntimeMagic || out_catalog == nullptr)
        {
            return RejectCatalog(L"nopeview_catalog_create: invalid runtime or output");
        }

        *out_catalog = nullptr;

        auto* catalog = new (std::nothrow) nopeview_catalog();
        if (catalog == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_OUT_OF_MEMORY, L"nopeview_catalog_create: allocation failed");
            return NOPEVIEW_ERR_OUT_OF_MEMORY;
        }

        catalog->state = std::make_shared<nopeview::kernel::CatalogState>();
        nopeview::kernel::CatalogState& state = *catalog->state;

        state.options.struct_size = sizeof(nopeview_catalog_options_t);
        state.options.struct_version = NOPEVIEW_CATALOG_OPTIONS_STRUCT_VERSION;
        state.options.scope = NOPEVIEW_CATALOG_CURRENT_DIRECTORY;
        state.options.sort = NOPEVIEW_CATALOG_SORT_NAME;
        state.options.show_hidden = 0;
        state.options.thumbnail_size = nopeview::kernel::kDefaultThumbnailSize;
        state.options.memory_cache_bytes = 0;
        state.options.disk_cache_bytes = 0;

        state.memory_limit = nopeview::kernel::DefaultMemoryLimit();
        state.disk_limit = nopeview::kernel::kDefaultDiskCache;
        state.disk_directory = nopeview::kernel::CacheDirectory();

        *out_catalog = catalog;
        nopeview::kernel::log::Write(nopeview::kernel::log::Level::kInfo, "catalog.create");
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_catalog_destroy(nopeview_catalog_t catalog)
    {
        if (catalog == nullptr)
        {
            return NOPEVIEW_OK;
        }

        if (!IsLiveCatalog(catalog))
        {
            return RejectCatalog(L"nopeview_catalog_destroy: handle is not a live catalog");
        }

        catalog->magic = 0;
        catalog->state->stopped.store(true, std::memory_order_release);
        {
            const std::lock_guard<std::mutex> lock(catalog->state->watch_mutex);
            nopeview::kernel::StopWatchLocked(*catalog->state);
        }

        catalog->state.reset();
        delete catalog;

        nopeview::kernel::log::Write(nopeview::kernel::log::Level::kInfo, "catalog.destroy");
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_catalog_set_directory(nopeview_catalog_t catalog, const wchar_t* path)
    {
        if (!IsLiveCatalog(catalog) || path == nullptr || path[0] == L'\0')
        {
            return RejectCatalog(L"nopeview_catalog_set_directory: invalid catalog or path");
        }

        const std::wstring directory = nopeview::kernel::NormalizeDirectory(path);
        if (directory.empty())
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_catalog_set_directory: the path cannot be normalized");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        {
            const std::lock_guard<std::mutex> lock(catalog->state->watch_mutex);
            nopeview::kernel::StopWatchLocked(*catalog->state);
        }

        const nopeview_result_t result = nopeview::kernel::Rescan(*catalog->state, directory);
        if (result == NOPEVIEW_OK)
        {
            nopeview::kernel::ResetError();
        }

        return result;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_catalog_get_directory(nopeview_catalog_t catalog,
                                                                   wchar_t* buffer,
                                                                   const size_t capacity,
                                                                   size_t* out_length)
    {
        if (!IsLiveCatalog(catalog))
        {
            return RejectCatalog(L"nopeview_catalog_get_directory: handle is not a live catalog");
        }

        std::wstring directory;
        {
            const std::lock_guard<std::mutex> lock(catalog->state->mutex);
            directory = catalog->state->directory;
        }

        const nopeview_result_t result = nopeview::kernel::CopyString(directory, buffer, capacity, out_length);
        if (result == NOPEVIEW_OK)
        {
            nopeview::kernel::ResetError();
        }

        return result;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_catalog_set_options(nopeview_catalog_t catalog,
                                                                 const nopeview_catalog_options_t* options)
    {
        if (!IsLiveCatalog(catalog) || options == nullptr || options->struct_size < sizeof(nopeview_catalog_options_t))
        {
            return RejectCatalog(L"nopeview_catalog_set_options: invalid catalog or structure");
        }

        nopeview_catalog_options_t copy = *options;
        copy.thumbnail_size =
            std::clamp(copy.thumbnail_size == 0 ? nopeview::kernel::kDefaultThumbnailSize : copy.thumbnail_size, 16u,
                       nopeview::kernel::kMaxThumbnailSize);
        copy.scope =
            copy.scope == NOPEVIEW_CATALOG_RECURSIVE ? NOPEVIEW_CATALOG_RECURSIVE : NOPEVIEW_CATALOG_CURRENT_DIRECTORY;
        copy.sort = copy.sort >= NOPEVIEW_CATALOG_SORT_NAME && copy.sort <= NOPEVIEW_CATALOG_SORT_SIZE
                        ? copy.sort
                        : NOPEVIEW_CATALOG_SORT_NAME;
        copy.show_hidden = copy.show_hidden != 0 ? 1 : 0;
        copy.struct_size = sizeof(copy);
        copy.struct_version = NOPEVIEW_CATALOG_OPTIONS_STRUCT_VERSION;

        std::wstring directory;
        {
            const std::lock_guard<std::mutex> lock(catalog->state->mutex);
            catalog->state->options = copy;
            directory = catalog->state->directory;
        }

        if (copy.memory_cache_bytes != 0 || copy.disk_cache_bytes != 0)
        {
            const std::lock_guard<std::mutex> lock(catalog->state->cache_mutex);
            if (copy.memory_cache_bytes != 0)
            {
                catalog->state->memory_limit = copy.memory_cache_bytes;
            }
            if (copy.disk_cache_bytes != 0)
            {
                catalog->state->disk_limit = copy.disk_cache_bytes;
            }
        }

        if (directory.empty())
        {
            nopeview::kernel::ResetError();
            return NOPEVIEW_OK;
        }

        const nopeview_result_t result = nopeview::kernel::Rescan(*catalog->state, directory);
        if (result == NOPEVIEW_OK)
        {
            nopeview::kernel::ResetError();
        }

        return result;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_catalog_refresh(nopeview_catalog_t catalog)
    {
        if (!IsLiveCatalog(catalog))
        {
            return RejectCatalog(L"nopeview_catalog_refresh: handle is not a live catalog");
        }

        std::wstring directory;
        {
            const std::lock_guard<std::mutex> lock(catalog->state->mutex);
            directory = catalog->state->directory;
        }

        const nopeview_result_t result = nopeview::kernel::Rescan(*catalog->state, directory);
        if (result == NOPEVIEW_OK)
        {
            nopeview::kernel::ResetError();
        }

        return result;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_catalog_get_entry_count(nopeview_catalog_t catalog, uint32_t* out_count)
    {
        if (!IsLiveCatalog(catalog) || out_count == nullptr)
        {
            return RejectCatalog(L"nopeview_catalog_get_entry_count: invalid catalog or output");
        }

        {
            const std::lock_guard<std::mutex> lock(catalog->state->mutex);
            *out_count = static_cast<std::uint32_t>(catalog->state->entries.size());
        }

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_catalog_get_entry(nopeview_catalog_t catalog,
                                                               const uint32_t index,
                                                               nopeview_catalog_entry_t* out_entry)
    {
        if (!IsLiveCatalog(catalog) || out_entry == nullptr ||
            out_entry->struct_size < sizeof(nopeview_catalog_entry_t))
        {
            return RejectCatalog(L"nopeview_catalog_get_entry: invalid catalog or structure");
        }

        const std::lock_guard<std::mutex> lock(catalog->state->mutex);
        if (index >= catalog->state->entries.size())
        {
            return RejectCatalog(L"nopeview_catalog_get_entry: the index is out of range");
        }

        const nopeview::kernel::CatalogEntry& entry = catalog->state->entries[index];
        out_entry->struct_size = sizeof(nopeview_catalog_entry_t);
        out_entry->struct_version = NOPEVIEW_CATALOG_ENTRY_STRUCT_VERSION;
        out_entry->flags = entry.flags;
        out_entry->name_length = static_cast<std::uint32_t>(entry.name.size());
        out_entry->path_length = static_cast<std::uint32_t>(entry.path.size());
        out_entry->reserved0 = 0;
        out_entry->file_size = entry.file_size;
        out_entry->modified_time = entry.modified_time;
        out_entry->format = entry.format;
        out_entry->reserved1 = 0;

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_catalog_get_entry_name(
        nopeview_catalog_t catalog, const uint32_t index, wchar_t* buffer, const size_t capacity, size_t* out_length)
    {
        if (!IsLiveCatalog(catalog))
        {
            return RejectCatalog(L"nopeview_catalog_get_entry_name: handle is not a live catalog");
        }

        std::wstring name;
        {
            const std::lock_guard<std::mutex> lock(catalog->state->mutex);
            if (index >= catalog->state->entries.size())
            {
                return RejectCatalog(L"nopeview_catalog_get_entry_name: the index is out of range");
            }

            name = catalog->state->entries[index].name;
        }

        const nopeview_result_t result = nopeview::kernel::CopyString(name, buffer, capacity, out_length);
        if (result == NOPEVIEW_OK)
        {
            nopeview::kernel::ResetError();
        }

        return result;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_catalog_get_entry_path(
        nopeview_catalog_t catalog, const uint32_t index, wchar_t* buffer, const size_t capacity, size_t* out_length)
    {
        if (!IsLiveCatalog(catalog))
        {
            return RejectCatalog(L"nopeview_catalog_get_entry_path: handle is not a live catalog");
        }

        std::wstring path;
        {
            const std::lock_guard<std::mutex> lock(catalog->state->mutex);
            if (index >= catalog->state->entries.size())
            {
                return RejectCatalog(L"nopeview_catalog_get_entry_path: the index is out of range");
            }

            path = catalog->state->entries[index].path;
        }

        const nopeview_result_t result = nopeview::kernel::CopyString(path, buffer, capacity, out_length);
        if (result == NOPEVIEW_OK)
        {
            nopeview::kernel::ResetError();
        }

        return result;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_catalog_get_thumbnail_id(nopeview_catalog_t catalog,
                                                                      const uint32_t index,
                                                                      uint64_t* out_id)
    {
        if (!IsLiveCatalog(catalog) || out_id == nullptr)
        {
            return RejectCatalog(L"nopeview_catalog_get_thumbnail_id: invalid catalog or output");
        }

        const std::lock_guard<std::mutex> lock(catalog->state->mutex);
        if (index >= catalog->state->entries.size())
        {
            return RejectCatalog(L"nopeview_catalog_get_thumbnail_id: the index is out of range");
        }

        *out_id =
            nopeview::kernel::ThumbnailIdFor(catalog->state->entries[index], catalog->state->options.thumbnail_size);
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_catalog_start_watch(nopeview_catalog_t catalog,
                                                                 nopeview_event_queue_t queue,
                                                                 const uint64_t request_id)
    {
        if (!IsLiveCatalog(catalog) || queue == nullptr || queue->magic != nopeview::kernel::kQueueMagic ||
            queue->queue == nullptr)
        {
            return RejectCatalog(L"nopeview_catalog_start_watch: invalid catalog or event queue");
        }

        std::wstring directory;
        {
            const std::lock_guard<std::mutex> lock(catalog->state->mutex);
            directory = catalog->state->directory;
        }

        if (directory.empty())
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_STATE,
                                          L"nopeview_catalog_start_watch: no directory is selected");
            return NOPEVIEW_ERR_INVALID_STATE;
        }

        const std::lock_guard<std::mutex> lock(catalog->state->watch_mutex);
        nopeview::kernel::StopWatchLocked(*catalog->state);

        auto* watch = new (std::nothrow) nopeview::kernel::Watch();
        if (watch == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_OUT_OF_MEMORY,
                                          L"nopeview_catalog_start_watch: allocation failed");
            return NOPEVIEW_ERR_OUT_OF_MEMORY;
        }

        watch->stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        watch->directory = directory;
        watch->queue = queue->queue;
        watch->request_id = request_id;

        if (watch->stop_event == nullptr)
        {
            delete watch;
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INTERNAL,
                                          L"nopeview_catalog_start_watch: the stop event failed");
            return NOPEVIEW_ERR_INTERNAL;
        }

        catalog->state->watch = watch;
        watch->thread = std::thread(
            [watch]
            {
                watch->Run();
            });

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_catalog_stop_watch(nopeview_catalog_t catalog)
    {
        if (!IsLiveCatalog(catalog))
        {
            return RejectCatalog(L"nopeview_catalog_stop_watch: handle is not a live catalog");
        }

        {
            const std::lock_guard<std::mutex> lock(catalog->state->watch_mutex);
            nopeview::kernel::StopWatchLocked(*catalog->state);
        }

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_catalog_request_thumbnails(nopeview_catalog_t catalog,
                                                                        nopeview_task_t pool,
                                                                        nopeview_event_queue_t queue,
                                                                        const uint64_t request_id,
                                                                        const uint32_t max_size)
    {
        if (!IsLiveCatalog(catalog) || pool == nullptr || pool->magic != nopeview::kernel::kPoolMagic ||
            queue == nullptr || queue->magic != nopeview::kernel::kQueueMagic || queue->queue == nullptr)
        {
            return RejectCatalog(L"nopeview_catalog_request_thumbnails: invalid catalog, pool or queue");
        }

        struct Request
        {
            std::wstring path;
            std::uint32_t index = 0;
            std::uint64_t id = 0;
            std::uint32_t size = 0;
            std::int32_t format = NOPEVIEW_FORMAT_UNKNOWN;
        };

        std::vector<Request> requests;
        std::vector<Request> cached;

        {
            const std::lock_guard<std::mutex> lock(catalog->state->mutex);
            const std::uint32_t size = max_size == 0 ? catalog->state->options.thumbnail_size
                                                     : std::clamp(max_size, 16u, nopeview::kernel::kMaxThumbnailSize);

            const std::lock_guard<std::mutex> cache_lock(catalog->state->cache_mutex);
            nopeview::kernel::MeasureDiskCache(*catalog->state);

            for (std::size_t index = 0; index < catalog->state->entries.size(); ++index)
            {
                const nopeview::kernel::CatalogEntry& entry = catalog->state->entries[index];
                const std::uint64_t id = nopeview::kernel::ThumbnailIdFor(entry, size);

                if (catalog->state->in_flight.find(id) != catalog->state->in_flight.end())
                {
                    continue;
                }

                if (catalog->state->memory_cache.find(id) != catalog->state->memory_cache.end())
                {
                    cached.push_back(Request{entry.path, static_cast<std::uint32_t>(index), id, size, entry.format});
                    continue;
                }

                catalog->state->in_flight.insert(id);
                requests.push_back(Request{entry.path, static_cast<std::uint32_t>(index), id, size, entry.format});
            }
        }

        const std::shared_ptr<nopeview::kernel::CatalogState> state = catalog->state;
        const std::shared_ptr<nopeview::kernel::EventQueue> event_queue = queue->queue;

        for (const Request& request : cached)
        {
            const std::shared_ptr<nopeview::kernel::Thumbnail> thumbnail =
                nopeview::kernel::GetMemoryThumbnail(*state, request.id);
            if (thumbnail != nullptr)
            {
                nopeview::kernel::PushThumbnailEvent(event_queue, request_id, request.id, request.index, NOPEVIEW_OK,
                                                     thumbnail->width, thumbnail->height, request.format);
            }
        }

        for (const Request& request : requests)
        {
            pool->pool.Submit(nopeview::kernel::Priority::kLow,
                              [state, event_queue, request_id, request]
                              {
                                  if (state->stopped.load(std::memory_order_acquire))
                                  {
                                      return;
                                  }

                                  std::shared_ptr<nopeview::kernel::Thumbnail> thumbnail =
                                      nopeview::kernel::GetMemoryThumbnail(*state, request.id);

                                  if (thumbnail == nullptr)
                                  {
                                      auto from_disk = std::make_shared<nopeview::kernel::Thumbnail>();
                                      {
                                          const std::lock_guard<std::mutex> lock(state->cache_mutex);
                                          nopeview::kernel::MeasureDiskCache(*state);
                                          if (nopeview::kernel::LoadDiskThumbnail(*state, request.id, from_disk.get()))
                                          {
                                              thumbnail = from_disk;
                                          }
                                      }

                                      if (thumbnail != nullptr)
                                      {
                                          nopeview::kernel::PutMemoryThumbnail(*state, request.id, thumbnail);
                                      }
                                  }

                                  if (thumbnail == nullptr)
                                  {
                                      nopeview::kernel::DecodedImage image;
                                      const nopeview_result_t result =
                                          nopeview::kernel::CreateThumbnail(request.path, request.size, &image);

                                      if (result != NOPEVIEW_OK)
                                      {
                                          nopeview::kernel::MarkBroken(*state, request.path, true);
                                          nopeview::kernel::log::Fields fields;
                                          fields.WideString("path", request.path.c_str());
                                          fields.Integer("result", result);
                                          nopeview::kernel::log::Write(nopeview::kernel::log::Level::kWarn,
                                                                       "catalog.thumbnail_failed", fields);
                                          nopeview::kernel::PushThumbnailEvent(event_queue, request_id, request.id,
                                                                               request.index, result, 0, 0,
                                                                               request.format);
                                      }
                                      else
                                      {
                                          auto created = std::make_shared<nopeview::kernel::Thumbnail>();
                                          created->width = image.width;
                                          created->height = image.height;
                                          created->stride = image.stride;
                                          created->pixels = std::move(image.pixels);
                                          thumbnail = created;

                                          nopeview::kernel::PutMemoryThumbnail(*state, request.id, created);
                                          {
                                              const std::lock_guard<std::mutex> lock(state->cache_mutex);
                                              nopeview::kernel::SaveDiskThumbnail(*state, request.id, *created);
                                          }
                                          nopeview::kernel::PushThumbnailEvent(
                                              event_queue, request_id, request.id, request.index, NOPEVIEW_OK,
                                              created->width, created->height, request.format);
                                      }
                                  }
                                  else
                                  {
                                      nopeview::kernel::PushThumbnailEvent(event_queue, request_id, request.id,
                                                                           request.index, NOPEVIEW_OK, thumbnail->width,
                                                                           thumbnail->height, request.format);
                                  }

                                  {
                                      const std::lock_guard<std::mutex> lock(state->cache_mutex);
                                      state->in_flight.erase(request.id);
                                  }
                              });
        }

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_catalog_get_thumbnail(nopeview_catalog_t catalog,
                                                                   const uint64_t thumbnail_id,
                                                                   nopeview_image_t* out_image)
    {
        if (!IsLiveCatalog(catalog) || out_image == nullptr || out_image->struct_size < sizeof(nopeview_image_t))
        {
            return RejectCatalog(L"nopeview_catalog_get_thumbnail: invalid catalog or structure");
        }

        std::shared_ptr<nopeview::kernel::Thumbnail> thumbnail;
        {
            const std::lock_guard<std::mutex> lock(catalog->state->cache_mutex);
            const auto entry = catalog->state->memory_cache.find(thumbnail_id);
            if (entry == catalog->state->memory_cache.end())
            {
                nopeview::kernel::RecordError(NOPEVIEW_ERR_NOT_FOUND, L"nopeview_catalog_get_thumbnail: not cached");
                return NOPEVIEW_ERR_NOT_FOUND;
            }

            catalog->state->lru.remove(thumbnail_id);
            catalog->state->lru.push_front(thumbnail_id);
            catalog->state->last_borrowed = entry->second;
            thumbnail = entry->second;
        }

        out_image->struct_size = sizeof(nopeview_image_t);
        out_image->struct_version = NOPEVIEW_IMAGE_STRUCT_VERSION;
        out_image->width = thumbnail->width;
        out_image->height = thumbnail->height;
        out_image->stride = thumbnail->stride;
        out_image->pixel_format = NOPEVIEW_PIXEL_FORMAT_BGRA8_PREMULTIPLIED;
        out_image->reserved0 = 0;
        out_image->pixels = thumbnail->pixels.data();
        out_image->byte_size = thumbnail->pixels.size();

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_catalog_set_entry_broken(nopeview_catalog_t catalog,
                                                                      const uint32_t index,
                                                                      const int32_t broken)
    {
        if (!IsLiveCatalog(catalog))
        {
            return RejectCatalog(L"nopeview_catalog_set_entry_broken: handle is not a live catalog");
        }

        std::wstring path;
        {
            const std::lock_guard<std::mutex> lock(catalog->state->mutex);
            if (index >= catalog->state->entries.size())
            {
                return RejectCatalog(L"nopeview_catalog_set_entry_broken: the index is out of range");
            }

            nopeview::kernel::CatalogEntry& entry = catalog->state->entries[index];
            if (broken != 0)
            {
                entry.flags |= NOPEVIEW_CATALOG_ENTRY_BROKEN;
            }
            else
            {
                entry.flags &= ~static_cast<std::uint32_t>(NOPEVIEW_CATALOG_ENTRY_BROKEN);
            }

            path = entry.path;
        }

        nopeview::kernel::MarkBroken(*catalog->state, path, broken != 0);
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }
} // extern "C"
