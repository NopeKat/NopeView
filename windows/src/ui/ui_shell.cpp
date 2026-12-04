#include "ui_shell.h"
#include "ui_renderer.h"

#include <windows.h>
#include <windowsx.h>
#include <commdlg.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <new>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

/*
 * P2 shell: one window with a file list, a thumbnail strip, the image surface and
 * a command bar. The kernel decodes on its own pool, scans the catalog and
 * watches the directory; this file drains events, maps input onto the view
 * handle and asks Direct2D to paint. Mica and Acrylic stay forbidden, so the
 * window is fully opaque.
 */

namespace
{

    constexpr wchar_t kWindowClassName[] = L"NopeViewMainWindow";
    constexpr wchar_t kWindowTitle[] = L"NopeView";
    constexpr int kDefaultWidth = 1280;
    constexpr int kDefaultHeight = 820;
    constexpr UINT kMessageWake = WM_APP + 1;
    constexpr UINT_PTR kAnimationTimer = 1;
    constexpr double kWheelStep = 1.2;
    constexpr std::uint64_t kPreloadFirstId = 1000000;
    constexpr std::uint64_t kWatchRequestId = 0x7FFF0001ull;
    constexpr std::uint64_t kClipboardImageId = 0x8000000000000000ull;
    constexpr std::uint32_t kDefaultThumbnailSize = 128;
    constexpr std::size_t kPreloadNeighbours = 2;
    constexpr std::size_t kPreloadLimit = 6;

    std::wstring Lower(std::wstring text)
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

    std::uint64_t HashKey(const std::wstring& text)
    {
        std::uint64_t hash = 1469598103934665603ull;
        for (const wchar_t character : text)
        {
            hash ^= static_cast<std::uint64_t>(character);
            hash *= 1099511628211ull;
        }

        return hash == 0 ? 1 : hash;
    }

    std::wstring FileNameOf(const std::wstring& path)
    {
        const std::size_t separator = path.find_last_of(L"\\/");
        return separator == std::wstring::npos ? path : path.substr(separator + 1);
    }

    std::wstring ParentOf(const std::wstring& path)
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

    std::wstring FullPathOf(const std::wstring& path)
    {
        const DWORD required = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
        if (required == 0)
        {
            return path;
        }

        std::vector<wchar_t> buffer(static_cast<std::size_t>(required) + 1, L'\0');
        const DWORD length = GetFullPathNameW(path.c_str(), static_cast<DWORD>(buffer.size()), buffer.data(), nullptr);
        if (length == 0 || length >= buffer.size())
        {
            return path;
        }

        return std::wstring(buffer.data(), length);
    }

    bool IsDirectoryPath(const std::wstring& path)
    {
        const DWORD attributes = GetFileAttributesW(path.c_str());
        return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }

    struct ListItem
    {
        std::wstring name;
        std::wstring path;
        std::wstring key;
        std::uint64_t thumbnail_id = 0;
        std::uint64_t image_id = 0;
        bool broken = false;
    };

    struct Thumbnail
    {
        std::vector<std::uint8_t> pixels;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t stride = 0;
    };

    struct ShellState
    {
        HWND window = nullptr;
        nopeview_runtime_t runtime = nullptr;
        nopeview_task_t pool = nullptr;
        nopeview_event_queue_t events = nullptr;
        nopeview_catalog_t catalog = nullptr;
        nopeview_cancel_token_t token = nullptr;
        nopeview_document_t document = nullptr;
        nopeview_view_t view = nullptr;
        nopeview_image_t image{};
        nopeview_document_info_t info{};
        bool has_image = false;
        bool temporary = false;
        bool viewport_ready = false;
        std::uint64_t request_id = 0;
        std::uint64_t pending_id = 0;
        std::uint64_t current_id = 0;
        std::wstring pending_path;
        std::wstring current_path;
        std::wstring current_key;
        std::uint64_t clipboard_counter = 0;

        std::vector<ListItem> items;
        int selected = -1;
        int first_row = 0;
        std::uint32_t thumbnail_size = kDefaultThumbnailSize;
        std::unordered_map<std::wstring, Thumbnail> thumbnails;

        std::unordered_map<std::uint64_t, std::wstring> preload_requests;
        std::unordered_map<std::wstring, std::uint64_t> preload_inflight;
        std::unordered_map<std::wstring, nopeview_document_t> preloaded;
        std::uint64_t preload_id = kPreloadFirstId;

        std::uint32_t frame_count = 1;
        std::uint32_t frame_index = 0;
        std::vector<std::uint32_t> frame_delays;
        bool animated = false;
        bool playing = false;

        int32_t scope = NOPEVIEW_CATALOG_CURRENT_DIRECTORY;
        int32_t sort = NOPEVIEW_CATALOG_SORT_NAME;
        bool show_hidden = false;
        bool confirm_delete = true;

        bool dragging = false;
        bool control_down = false;
        POINT drag_origin{};
        std::wstring status;
        std::wstring notice;
        nopeview::ui::Renderer renderer;
    };

    ShellState* StateOf(const HWND window)
    {
        return reinterpret_cast<ShellState*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    }

    void Invalidate(ShellState& state)
    {
        InvalidateRect(state.window, nullptr, FALSE);
    }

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

    /* Keeps the thumbnail at twice the list box size, so it stays crisp per monitor DPI. */
    std::uint32_t ComputeThumbnailSize(const HWND window)
    {
        const UINT dpi = GetDpiForWindow(window);
        const double scale = dpi == 0 ? 1.0 : static_cast<double>(dpi) / 96.0;
        const double target = static_cast<double>(nopeview::ui::kThumbnailBox) * scale * 2.0;
        return std::clamp(static_cast<std::uint32_t>(std::lround(target)), 64u, 256u);
    }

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

    void UpdateStatus(ShellState& state)
    {
        if (!state.has_image)
        {
            if (!state.items.empty())
            {
                wchar_t buffer[64] = {};
                std::swprintf(buffer, std::size(buffer), L"%zu images", state.items.size());
                state.status = buffer;
            }
            else
            {
                state.status.clear();
            }

            return;
        }

        const nopeview_view_state_t view_state = CurrentViewState(state);
        wchar_t zoom_text[32] = {};
        std::swprintf(zoom_text, std::size(zoom_text), L"%.0f%%", view_state.zoom * 100.0);

        const std::wstring size_text = FormatBytes(state.info.file_size);

        wchar_t buffer[384] = {};
        std::swprintf(buffer, std::size(buffer), L"%u × %u   ·   %ls   ·   %ls   ·   %ls", state.info.width,
                      state.info.height, FormatLabel(state.info.format), size_text.c_str(), zoom_text);

        std::wstring status = state.temporary ? std::wstring(L"Clipboard   ·   ") + buffer : buffer;
        if (!state.temporary && state.selected >= 0 && !state.items.empty())
        {
            wchar_t position[64] = {};
            std::swprintf(position, std::size(position), L"   ·   %d/%zu", state.selected + 1, state.items.size());
            status += position;
        }

        if (state.animated)
        {
            wchar_t frames[64] = {};
            std::swprintf(frames, std::size(frames), L"   ·   GIF %u/%u%s", state.frame_index + 1, state.frame_count,
                          state.playing ? L"" : L" (paused)");
            status += frames;
        }

        state.status = status;
    }

    int VisibleFirstRow(const ShellState& state)
    {
        RECT client{};
        GetClientRect(state.window, &client);
        const float height = static_cast<float>(client.bottom - client.top) - nopeview::ui::kCommandBarHeight -
                             nopeview::ui::kStatusBarHeight;
        const int visible = std::max(1, static_cast<int>(height / nopeview::ui::kRowHeight));
        const int maximum = std::max(0, static_cast<int>(state.items.size()) - visible);
        return std::clamp(state.first_row, 0, maximum);
    }

    int VisibleRowCount(const ShellState& state)
    {
        RECT client{};
        GetClientRect(state.window, &client);
        const float height = static_cast<float>(client.bottom - client.top) - nopeview::ui::kCommandBarHeight -
                             nopeview::ui::kStatusBarHeight;
        return std::max(1, static_cast<int>(height / nopeview::ui::kRowHeight));
    }

    void EnsureSelectionVisible(ShellState& state)
    {
        if (state.selected < 0)
        {
            return;
        }

        const int visible = VisibleRowCount(state);
        state.first_row = VisibleFirstRow(state);
        if (state.selected < state.first_row)
        {
            state.first_row = state.selected;
        }
        else if (state.selected >= state.first_row + visible)
        {
            state.first_row = state.selected - visible + 1;
        }

        state.first_row = VisibleFirstRow(state);
    }

    void KillAnimation(ShellState& state)
    {
        if (state.window != nullptr)
        {
            KillTimer(state.window, kAnimationTimer);
        }
    }

    void StartAnimation(ShellState& state)
    {
        KillAnimation(state);
        if (!state.animated || !state.playing || state.frame_delays.empty())
        {
            return;
        }

        const std::uint32_t delay = std::clamp(
            state.frame_delays[std::min<std::size_t>(state.frame_index, state.frame_delays.size() - 1)], 20u, 10000u);
        SetTimer(state.window, kAnimationTimer, delay, nullptr);
    }

    void CloseDocument(ShellState& state)
    {
        KillAnimation(state);

        if (state.document != nullptr)
        {
            nopeview_document_close(state.document);
            state.document = nullptr;
        }

        state.image = nopeview_image_t();
        state.info = nopeview_document_info_t();
        state.has_image = false;
        state.temporary = false;
        state.current_id = 0;
        state.current_path.clear();
        state.current_key.clear();
        state.frame_count = 1;
        state.frame_index = 0;
        state.frame_delays.clear();
        state.animated = false;
        state.playing = false;
        state.renderer.ClearImage();
        UpdateStatus(state);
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
        state.renderer.Resize(static_cast<UINT>(std::max(0.0, width)), static_cast<UINT>(std::max(0.0, height)));

        if (state.view != nullptr)
        {
            const double image_width = std::max(0.0, width - nopeview::ui::kListWidth - 1.0);
            const double image_height =
                std::max(0.0, height - nopeview::ui::kCommandBarHeight - nopeview::ui::kStatusBarHeight);
            nopeview_view_set_viewport(state.view, image_width, image_height);
            state.viewport_ready = true;
            UpdateStatus(state);
        }
    }

    void RequestThumbnails(ShellState& state)
    {
        if (state.catalog == nullptr || state.pool == nullptr || state.events == nullptr || state.items.empty())
        {
            return;
        }

        nopeview_catalog_request_thumbnails(state.catalog, state.pool, state.events, 0x7FFF0002ull,
                                            state.thumbnail_size);
    }

    void ClosePreloads(ShellState& state)
    {
        for (auto& entry : state.preloaded)
        {
            if (entry.second != nullptr)
            {
                nopeview_document_close(entry.second);
            }
        }

        state.preloaded.clear();
        state.preload_inflight.clear();
        state.preload_requests.clear();
    }

    void RefreshList(ShellState& state);

    void SchedulePreload(ShellState& state)
    {
        if (state.selected < 0 || state.items.empty())
        {
            ClosePreloads(state);
            return;
        }

        std::unordered_set<std::wstring> wanted;
        const int first = std::max(0, state.selected - static_cast<int>(kPreloadNeighbours));
        const int last =
            std::min(static_cast<int>(state.items.size()) - 1, state.selected + static_cast<int>(kPreloadNeighbours));
        for (int index = first; index <= last; ++index)
        {
            if (index == state.selected)
            {
                continue;
            }

            wanted.insert(state.items[static_cast<std::size_t>(index)].key);
        }

        for (auto entry = state.preloaded.begin(); entry != state.preloaded.end();)
        {
            if (wanted.find(entry->first) == wanted.end())
            {
                nopeview_document_close(entry->second);
                entry = state.preloaded.erase(entry);
            }
            else
            {
                ++entry;
            }
        }

        for (const std::wstring& key : wanted)
        {
            if (state.preloaded.find(key) != state.preloaded.end() ||
                state.preload_inflight.find(key) != state.preload_inflight.end())
            {
                continue;
            }

            const auto item = std::find_if(state.items.begin(), state.items.end(),
                                           [&key](const ListItem& candidate)
                                           {
                                               return candidate.key == key;
                                           });
            if (item == state.items.end())
            {
                continue;
            }

            const std::uint64_t id = state.preload_id++;
            state.preload_inflight[key] = id;
            state.preload_requests[id] = key;

            if (nopeview_document_open_async(state.pool, item->path.c_str(), NOPEVIEW_PRIORITY_LOW, nullptr,
                                             state.events, id) != NOPEVIEW_OK)
            {
                state.preload_inflight.erase(key);
                state.preload_requests.erase(id);
            }
        }
    }

    std::wstring EntryName(nopeview_catalog_t catalog, const std::uint32_t index)
    {
        nopeview_catalog_entry_t entry{};
        entry.struct_size = sizeof(entry);
        entry.struct_version = NOPEVIEW_CATALOG_ENTRY_STRUCT_VERSION;
        if (nopeview_catalog_get_entry(catalog, index, &entry) != NOPEVIEW_OK)
        {
            return {};
        }

        std::vector<wchar_t> buffer(static_cast<std::size_t>(entry.name_length) + 1, L'\0');
        std::size_t length = 0;
        if (nopeview_catalog_get_entry_name(catalog, index, buffer.data(), buffer.size(), &length) != NOPEVIEW_OK)
        {
            return {};
        }

        return std::wstring(buffer.data(), length);
    }

    std::wstring EntryPath(nopeview_catalog_t catalog, const std::uint32_t index)
    {
        nopeview_catalog_entry_t entry{};
        entry.struct_size = sizeof(entry);
        entry.struct_version = NOPEVIEW_CATALOG_ENTRY_STRUCT_VERSION;
        if (nopeview_catalog_get_entry(catalog, index, &entry) != NOPEVIEW_OK)
        {
            return {};
        }

        std::vector<wchar_t> buffer(static_cast<std::size_t>(entry.path_length) + 1, L'\0');
        std::size_t length = 0;
        if (nopeview_catalog_get_entry_path(catalog, index, buffer.data(), buffer.size(), &length) != NOPEVIEW_OK)
        {
            return {};
        }

        return std::wstring(buffer.data(), length);
    }

    void RefreshList(ShellState& state)
    {
        if (state.catalog == nullptr)
        {
            return;
        }

        if (nopeview_catalog_refresh(state.catalog) != NOPEVIEW_OK)
        {
            return;
        }

        std::uint32_t count = 0;
        if (nopeview_catalog_get_entry_count(state.catalog, &count) != NOPEVIEW_OK)
        {
            return;
        }

        std::vector<ListItem> items;
        items.reserve(count);

        for (std::uint32_t index = 0; index < count; ++index)
        {
            nopeview_catalog_entry_t entry{};
            entry.struct_size = sizeof(entry);
            entry.struct_version = NOPEVIEW_CATALOG_ENTRY_STRUCT_VERSION;
            if (nopeview_catalog_get_entry(state.catalog, index, &entry) != NOPEVIEW_OK)
            {
                continue;
            }

            ListItem item;
            item.name = EntryName(state.catalog, index);
            item.path = EntryPath(state.catalog, index);
            if (item.path.empty())
            {
                continue;
            }

            item.key = Lower(item.path);
            item.image_id = HashKey(item.key);
            item.broken = (entry.flags & NOPEVIEW_CATALOG_ENTRY_BROKEN) != 0;
            nopeview_catalog_get_thumbnail_id(state.catalog, index, &item.thumbnail_id);
            items.push_back(std::move(item));
        }

        state.items = std::move(items);

        int next = -1;
        if (!state.current_key.empty())
        {
            const auto found = std::find_if(state.items.begin(), state.items.end(),
                                            [&state](const ListItem& item)
                                            {
                                                return item.key == state.current_key;
                                            });
            if (found != state.items.end())
            {
                next = static_cast<int>(std::distance(state.items.begin(), found));
            }
        }

        if (next < 0 && !state.items.empty())
        {
            next = std::clamp(state.selected, 0, static_cast<int>(state.items.size()) - 1);
        }

        state.selected = next;
        state.first_row = VisibleFirstRow(state);
        EnsureSelectionVisible(state);
        RequestThumbnails(state);
        UpdateStatus(state);
    }

    void ChangeDirectory(ShellState& state, const std::wstring& directory);

    void AttachDocument(ShellState& state,
                        nopeview_document_t document,
                        const std::uint64_t image_id,
                        const std::wstring& path,
                        const bool temporary)
    {
        if (document == nullptr)
        {
            return;
        }

        nopeview_document_info_t info{};
        info.struct_size = sizeof(info);
        info.struct_version = NOPEVIEW_DOCUMENT_INFO_STRUCT_VERSION;

        nopeview_image_t image{};
        image.struct_size = sizeof(image);
        image.struct_version = NOPEVIEW_IMAGE_STRUCT_VERSION;
        std::uint32_t first_delay = 0;

        if (nopeview_document_get_info(document, &info) != NOPEVIEW_OK ||
            nopeview_document_get_frame(document, 0, &image, &first_delay) != NOPEVIEW_OK)
        {
            nopeview_document_close(document);
            state.notice = L"The image cannot be displayed.";
            Invalidate(state);
            return;
        }

        if (state.view == nullptr)
        {
            if (nopeview_view_create(document, &state.view) != NOPEVIEW_OK)
            {
                nopeview_document_close(document);
                state.notice = L"The image cannot be displayed.";
                Invalidate(state);
                return;
            }
        }
        else if (nopeview_view_set_document(state.view, document, image_id) != NOPEVIEW_OK)
        {
            nopeview_document_close(document);
            state.notice = L"The image cannot be displayed.";
            Invalidate(state);
            return;
        }

        if (state.document != nullptr && state.document != document)
        {
            nopeview_document_close(state.document);
        }

        state.document = document;
        state.info = info;
        state.image = image;
        state.has_image = true;
        state.temporary = temporary;
        state.current_id = image_id;
        state.current_path = path;
        state.current_key = path.empty() ? std::wstring() : Lower(path);
        state.frame_index = 0;
        state.frame_count = 1;
        state.frame_delays.assign(1, first_delay);
        state.animated = false;
        state.playing = false;
        KillAnimation(state);

        std::uint32_t frame_count = 1;
        if (nopeview_document_get_frame_count(document, &frame_count) == NOPEVIEW_OK && frame_count > 1)
        {
            state.frame_count = frame_count;
            state.frame_delays.resize(frame_count, 100);
            for (std::uint32_t index = 0; index < frame_count; ++index)
            {
                nopeview_image_t frame{};
                frame.struct_size = sizeof(frame);
                frame.struct_version = NOPEVIEW_IMAGE_STRUCT_VERSION;
                std::uint32_t delay = 100;
                if (nopeview_document_get_frame(document, index, &frame, &delay) == NOPEVIEW_OK)
                {
                    state.frame_delays[index] = delay;
                }
            }

            state.animated = true;
            state.playing = true;
        }
        else
        {
            state.frame_delays.assign(1, 0);
        }

        state.renderer.SetImage(&state.image);
        state.notice.clear();

        if (!state.viewport_ready)
        {
            UpdateLayout(state);
        }
        else
        {
            UpdateStatus(state);
        }

        StartAnimation(state);
        UpdateStatus(state);
        Invalidate(state);
    }

    void OpenPath(ShellState& state, const std::wstring& path, const std::uint64_t image_id)
    {
        if (path.empty())
        {
            return;
        }

        if (state.token != nullptr)
        {
            nopeview_cancel_token_cancel(state.token);
            nopeview_cancel_token_destroy(state.token);
            state.token = nullptr;
        }

        ++state.request_id;
        state.pending_path = path;
        state.pending_id = image_id;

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

    void OpenIndex(ShellState& state, const int index)
    {
        if (index < 0 || static_cast<std::size_t>(index) >= state.items.size())
        {
            return;
        }

        state.selected = index;
        EnsureSelectionVisible(state);

        const ListItem& item = state.items[static_cast<std::size_t>(index)];
        if (!state.temporary && state.has_image && state.current_key == item.key)
        {
            return;
        }

        const auto prepared = state.preloaded.find(item.key);
        if (prepared != state.preloaded.end())
        {
            nopeview_document_t document = prepared->second;
            state.preloaded.erase(prepared);
            state.preload_inflight.erase(item.key);
            AttachDocument(state, document, item.image_id, item.path, false);
            SchedulePreload(state);
            return;
        }

        OpenPath(state, item.path, item.image_id);
    }

    void MoveSelection(ShellState& state, const int delta)
    {
        if (state.items.empty())
        {
            return;
        }

        int next = state.selected < 0 ? 0 : state.selected + delta;
        next = std::clamp(next, 0, static_cast<int>(state.items.size()) - 1);
        OpenIndex(state, next);
    }

    void HandleDocumentEvent(ShellState& state, const nopeview_event_t& event)
    {
        if (event.type == NOPEVIEW_EVENT_DOCUMENT_READY)
        {
            if (event.request_id == state.request_id)
            {
                if (event.document != nullptr)
                {
                    const std::wstring path = state.pending_path;
                    const std::uint64_t id = state.pending_id;
                    state.pending_path.clear();
                    AttachDocument(state, event.document, id, path, false);
                    SchedulePreload(state);
                }
            }
            else
            {
                const auto request = state.preload_requests.find(event.request_id);
                if (request != state.preload_requests.end())
                {
                    const std::wstring key = request->second;
                    state.preload_requests.erase(request);
                    state.preload_inflight.erase(key);

                    if (event.document != nullptr)
                    {
                        const auto existing = state.preloaded.find(key);
                        if (existing != state.preloaded.end())
                        {
                            nopeview_document_close(existing->second);
                            existing->second = event.document;
                        }
                        else
                        {
                            state.preloaded[key] = event.document;
                        }
                    }

                    while (state.preloaded.size() > kPreloadLimit)
                    {
                        nopeview_document_close(state.preloaded.begin()->second);
                        state.preloaded.erase(state.preloaded.begin());
                    }
                }
                else if (event.document != nullptr)
                {
                    nopeview_document_close(event.document);
                }
            }

            return;
        }

        if (event.type == NOPEVIEW_EVENT_DOCUMENT_FAILED)
        {
            if (event.request_id == state.request_id)
            {
                state.notice = event.message[0] != L'\0' ? event.message : L"The image cannot be opened.";

                if (!state.pending_path.empty())
                {
                    const std::wstring key = Lower(state.pending_path);
                    for (std::size_t index = 0; index < state.items.size(); ++index)
                    {
                        if (state.items[index].key == key)
                        {
                            state.items[index].broken = true;
                            nopeview_catalog_set_entry_broken(state.catalog, static_cast<std::uint32_t>(index), 1);
                            break;
                        }
                    }
                }
            }
            else
            {
                const auto request = state.preload_requests.find(event.request_id);
                if (request != state.preload_requests.end())
                {
                    state.preload_inflight.erase(request->second);
                    state.preload_requests.erase(request);
                }
            }

            Invalidate(state);
        }
    }

    void HandleThumbnailEvent(ShellState& state, const nopeview_event_t& event)
    {
        auto match = std::find_if(state.items.begin(), state.items.end(),
                                  [&event](const ListItem& item)
                                  {
                                      return item.thumbnail_id == event.item_id;
                                  });
        if (match == state.items.end())
        {
            return;
        }

        if (event.type == NOPEVIEW_EVENT_CATALOG_THUMBNAIL_FAILED)
        {
            match->broken = true;
            Invalidate(state);
            return;
        }

        nopeview_image_t image{};
        image.struct_size = sizeof(image);
        image.struct_version = NOPEVIEW_IMAGE_STRUCT_VERSION;
        if (nopeview_catalog_get_thumbnail(state.catalog, event.item_id, &image) != NOPEVIEW_OK ||
            image.pixels == nullptr)
        {
            return;
        }

        Thumbnail thumbnail;
        thumbnail.width = image.width;
        thumbnail.height = image.height;
        thumbnail.stride = image.stride;
        const auto* pixels = static_cast<const std::uint8_t*>(image.pixels);
        thumbnail.pixels.assign(pixels, pixels + image.byte_size);
        state.thumbnails[match->key] = std::move(thumbnail);
        Invalidate(state);
    }

    void DrainEvents(ShellState& state)
    {
        nopeview_event_t events[16] = {};
        std::size_t count = 0;

        while (nopeview_event_queue_poll(state.events, events, std::size(events), &count) == NOPEVIEW_OK && count > 0)
        {
            for (std::size_t index = 0; index < count; ++index)
            {
                const nopeview_event_t& event = events[index];
                switch (event.type)
                {
                    case NOPEVIEW_EVENT_DOCUMENT_READY:
                    case NOPEVIEW_EVENT_DOCUMENT_FAILED:
                        HandleDocumentEvent(state, event);
                        break;
                    case NOPEVIEW_EVENT_CATALOG_CHANGED:
                        RefreshList(state);
                        SchedulePreload(state);
                        Invalidate(state);
                        break;
                    case NOPEVIEW_EVENT_CATALOG_THUMBNAIL_READY:
                    case NOPEVIEW_EVENT_CATALOG_THUMBNAIL_FAILED:
                        HandleThumbnailEvent(state, event);
                        break;
                    default:
                        break;
                }
            }
        }
    }

    void ApplyOptions(ShellState& state)
    {
        nopeview_catalog_options_t options{};
        options.struct_size = sizeof(options);
        options.struct_version = NOPEVIEW_CATALOG_OPTIONS_STRUCT_VERSION;
        options.scope = state.scope;
        options.sort = state.sort;
        options.show_hidden = state.show_hidden ? 1 : 0;
        options.thumbnail_size = state.thumbnail_size;
        nopeview_catalog_set_options(state.catalog, &options);
        RefreshList(state);
        Invalidate(state);
    }

    void ChangeDirectory(ShellState& state, const std::wstring& directory)
    {
        if (state.catalog == nullptr || directory.empty())
        {
            return;
        }

        ClosePreloads(state);
        state.thumbnails.clear();
        state.selected = -1;
        state.first_row = 0;

        if (nopeview_catalog_set_directory(state.catalog, directory.c_str()) != NOPEVIEW_OK)
        {
            return;
        }

        ApplyOptions(state);
        nopeview_catalog_start_watch(state.catalog, state.events, kWatchRequestId);
    }

    void DeleteCurrent(ShellState& state)
    {
        if (state.selected < 0 || static_cast<std::size_t>(state.selected) >= state.items.size())
        {
            return;
        }

        const ListItem item = state.items[static_cast<std::size_t>(state.selected)];

        if (state.confirm_delete)
        {
            std::wstring question = L"Move this file to the Recycle Bin?\n\n" + item.path;
            if (MessageBoxW(state.window, question.c_str(), L"NopeView", MB_YESNO | MB_ICONQUESTION) != IDYES)
            {
                return;
            }
        }

        std::vector<wchar_t> from(item.path.begin(), item.path.end());
        from.push_back(L'\0');
        from.push_back(L'\0');

        SHFILEOPSTRUCTW operation{};
        operation.hwnd = state.window;
        operation.wFunc = FO_DELETE;
        operation.pFrom = from.data();
        operation.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;

        const int result = SHFileOperationW(&operation);
        if (result != 0 || operation.fAnyOperationsAborted != FALSE)
        {
            state.notice = L"The file cannot be moved to the Recycle Bin.";
            Invalidate(state);
            return;
        }

        const bool deleting_current = !state.temporary && state.current_key == item.key;
        RefreshList(state);
        if (deleting_current)
        {
            CloseDocument(state);
        }

        if (!state.items.empty())
        {
            state.selected = std::clamp(state.selected, 0, static_cast<int>(state.items.size()) - 1);
            OpenIndex(state, state.selected);
        }
        else
        {
            state.selected = -1;
        }

        Invalidate(state);
    }

    bool ReadClipboardImage(HWND window, std::vector<std::uint8_t>* out_bytes)
    {
        if (OpenClipboard(window) == FALSE)
        {
            return false;
        }

        bool copied = false;
        const UINT png_format = RegisterClipboardFormatW(L"PNG");

        if (png_format != 0 && IsClipboardFormatAvailable(png_format) != FALSE)
        {
            HANDLE handle = GetClipboardData(png_format);
            if (handle != nullptr)
            {
                const SIZE_T size = GlobalSize(handle);
                const void* data = GlobalLock(handle);
                if (data != nullptr && size > 0)
                {
                    const auto* bytes = static_cast<const std::uint8_t*>(data);
                    out_bytes->assign(bytes, bytes + size);
                    copied = true;
                }
                if (data != nullptr)
                {
                    GlobalUnlock(handle);
                }
            }
        }
        else
        {
            const UINT dib_format = IsClipboardFormatAvailable(CF_DIBV5) != FALSE ? CF_DIBV5 : CF_DIB;
            if (IsClipboardFormatAvailable(dib_format) != FALSE)
            {
                HANDLE handle = GetClipboardData(dib_format);
                if (handle != nullptr)
                {
                    const SIZE_T size = GlobalSize(handle);
                    const void* data = GlobalLock(handle);
                    if (data != nullptr && size >= sizeof(BITMAPINFOHEADER))
                    {
                        const auto* header = static_cast<const BITMAPINFOHEADER*>(data);
                        if (header->biSize >= 40 && header->biWidth > 0 && header->biHeight != 0)
                        {
                            std::uint32_t palette = 0;
                            if (header->biBitCount <= 8)
                            {
                                const std::uint32_t colours =
                                    header->biClrUsed != 0 ? header->biClrUsed : (1u << header->biBitCount);
                                palette = colours * 4u;
                            }
                            else if (header->biSize == 40 && header->biCompression == BI_BITFIELDS &&
                                     (header->biBitCount == 16 || header->biBitCount == 32))
                            {
                                palette = 12;
                            }

                            const std::uint64_t offset = 14ull + header->biSize + palette;
                            const std::uint32_t height = header->biHeight < 0
                                                             ? static_cast<std::uint32_t>(-header->biHeight)
                                                             : static_cast<std::uint32_t>(header->biHeight);
                            const std::uint64_t row =
                                ((static_cast<std::uint64_t>(header->biWidth) * header->biBitCount + 31) / 32) * 4;
                            const std::uint64_t image_bytes =
                                header->biSizeImage != 0 ? header->biSizeImage : row * height;

                            if (offset + image_bytes <= size)
                            {
                                out_bytes->assign(static_cast<std::size_t>(offset + image_bytes), 0);
                                BITMAPFILEHEADER file_header{};
                                file_header.bfType = 0x4D42;
                                file_header.bfSize = static_cast<DWORD>(out_bytes->size());
                                file_header.bfOffBits = static_cast<DWORD>(offset);
                                std::memcpy(out_bytes->data(), &file_header, sizeof(file_header));
                                std::memcpy(out_bytes->data() + sizeof(file_header), data,
                                            static_cast<std::size_t>(offset) - sizeof(file_header));
                                copied = true;
                            }
                        }
                    }
                    if (data != nullptr)
                    {
                        GlobalUnlock(handle);
                    }
                }
            }

            /* Some apps only publish CF_BITMAP, so convert it to a DIB here. */
            if (!copied && IsClipboardFormatAvailable(CF_BITMAP) != FALSE)
            {
                HANDLE handle = GetClipboardData(CF_BITMAP);
                BITMAP bitmap{};
                if (handle != nullptr &&
                    GetObjectW(handle, static_cast<int>(sizeof(bitmap)), &bitmap) == static_cast<int>(sizeof(bitmap)) &&
                    bitmap.bmWidth > 0 && bitmap.bmHeight > 0)
                {
                    const std::uint32_t width = static_cast<std::uint32_t>(bitmap.bmWidth);
                    const std::uint32_t height = static_cast<std::uint32_t>(bitmap.bmHeight);
                    const std::uint64_t row = static_cast<std::uint64_t>(width) * 4ull;
                    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(row * height), 0);

                    BITMAPINFO info{};
                    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                    info.bmiHeader.biWidth = static_cast<LONG>(width);
                    info.bmiHeader.biHeight = static_cast<LONG>(height);
                    info.bmiHeader.biPlanes = 1;
                    info.bmiHeader.biBitCount = 32;
                    info.bmiHeader.biCompression = BI_RGB;
                    info.bmiHeader.biSizeImage = static_cast<DWORD>(row * height);

                    HDC screen = GetDC(nullptr);
                    if (screen != nullptr)
                    {
                        const int lines = GetDIBits(screen, static_cast<HBITMAP>(handle), 0, height, pixels.data(),
                                                    &info, DIB_RGB_COLORS);
                        ReleaseDC(nullptr, screen);

                        if (lines == static_cast<int>(height))
                        {
                            const std::uint64_t offset = 14ull + sizeof(BITMAPINFOHEADER);
                            out_bytes->assign(static_cast<std::size_t>(offset + row * height), 0);
                            BITMAPFILEHEADER file_header{};
                            file_header.bfType = 0x4D42;
                            file_header.bfSize = static_cast<DWORD>(out_bytes->size());
                            file_header.bfOffBits = static_cast<DWORD>(offset);
                            std::memcpy(out_bytes->data(), &file_header, sizeof(file_header));
                            std::memcpy(out_bytes->data() + sizeof(file_header), &info.bmiHeader,
                                        sizeof(BITMAPINFOHEADER));
                            std::memcpy(out_bytes->data() + offset, pixels.data(),
                                        static_cast<std::size_t>(row * height));
                            copied = true;
                        }
                    }
                }
            }
        }

        CloseClipboard();
        return copied;
    }

    void PasteClipboard(ShellState& state)
    {
        std::vector<std::uint8_t> bytes;
        if (!ReadClipboardImage(state.window, &bytes))
        {
            state.notice = L"The clipboard holds no image.";
            Invalidate(state);
            return;
        }

        nopeview_document_t document = nullptr;
        const nopeview_result_t result =
            nopeview_document_open_memory(state.runtime, bytes.data(), bytes.size(), &document);
        if (result != NOPEVIEW_OK || document == nullptr)
        {
            wchar_t message[512] = {};
            nopeview_get_error(message, std::size(message));
            state.notice = message[0] != L'\0' ? message : L"The pasted image cannot be decoded.";
            Invalidate(state);
            return;
        }

        ++state.clipboard_counter;
        AttachDocument(state, document, kClipboardImageId | state.clipboard_counter, L"", true);
        state.notice = L"Pasted image: press Ctrl+S to save it as PNG.";
        Invalidate(state);
    }

    void SaveAs(ShellState& state)
    {
        if (state.document == nullptr)
        {
            return;
        }

        wchar_t file_name[MAX_PATH] = L"clipboard.png";
        if (!state.current_path.empty())
        {
            std::wstring name = FileNameOf(state.current_path);
            const std::size_t dot = name.find_last_of(L'.');
            if (dot != std::wstring::npos)
            {
                name = name.substr(0, dot);
            }
            name += L".png";
            const std::size_t copied = std::min(name.size(), std::size(file_name) - 1);
            std::copy_n(name.c_str(), copied, file_name);
            file_name[copied] = L'\0';
        }

        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = state.window;
        dialog.lpstrFilter = L"PNG image\0*.png\0All files\0*.*\0";
        dialog.lpstrFile = file_name;
        dialog.nMaxFile = static_cast<DWORD>(std::size(file_name));
        dialog.lpstrDefExt = L"png";
        dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

        if (GetSaveFileNameW(&dialog) == FALSE)
        {
            return;
        }

        const nopeview_result_t result = nopeview_document_save_png(state.document, file_name);
        if (result != NOPEVIEW_OK)
        {
            wchar_t message[512] = {};
            nopeview_get_error(message, std::size(message));
            state.notice = message[0] != L'\0' ? message : L"The file cannot be saved.";
        }
        else
        {
            state.notice = std::wstring(L"Saved ") + file_name;
        }

        Invalidate(state);
    }

    std::vector<nopeview::ui::CommandButton> BuildCommands(const ShellState& state)
    {
        std::vector<nopeview::ui::CommandButton> commands;

        commands.push_back({state.scope == NOPEVIEW_CATALOG_RECURSIVE ? L"Recursive" : L"Folder",
                            state.scope == NOPEVIEW_CATALOG_RECURSIVE});
        const wchar_t* sort = state.sort == NOPEVIEW_CATALOG_SORT_TIME   ? L"Sort: Time"
                              : state.sort == NOPEVIEW_CATALOG_SORT_SIZE ? L"Sort: Size"
                                                                         : L"Sort: Name";
        commands.push_back({sort, state.sort != NOPEVIEW_CATALOG_SORT_NAME});
        commands.push_back({state.show_hidden ? L"Hidden: On" : L"Hidden: Off", state.show_hidden});
        commands.push_back({state.confirm_delete ? L"Confirm: On" : L"Confirm: Off", state.confirm_delete});
        commands.push_back({L"Delete", false});
        commands.push_back({L"Paste", false});
        commands.push_back({L"Save As", false});
        commands.push_back(
            {state.animated ? (state.playing ? L"Pause" : L"Play") : L"Play", state.animated && state.playing});
        return commands;
    }

    void InvokeCommand(ShellState& state, const std::size_t index)
    {
        switch (index)
        {
            case 0:
                state.scope = state.scope == NOPEVIEW_CATALOG_RECURSIVE ? NOPEVIEW_CATALOG_CURRENT_DIRECTORY
                                                                        : NOPEVIEW_CATALOG_RECURSIVE;
                ApplyOptions(state);
                break;
            case 1:
                state.sort = (state.sort + 1) % 3;
                ApplyOptions(state);
                break;
            case 2:
                state.show_hidden = !state.show_hidden;
                ApplyOptions(state);
                break;
            case 3:
                state.confirm_delete = !state.confirm_delete;
                Invalidate(state);
                break;
            case 4:
                DeleteCurrent(state);
                break;
            case 5:
                PasteClipboard(state);
                break;
            case 6:
                SaveAs(state);
                break;
            case 7:
                if (state.animated)
                {
                    state.playing = !state.playing;
                    if (state.playing)
                    {
                        StartAnimation(state);
                    }
                    else
                    {
                        KillAnimation(state);
                    }
                    UpdateStatus(state);
                    Invalidate(state);
                }
                break;
            default:
                break;
        }
    }

    nopeview::ui::Frame BuildFrame(ShellState& state)
    {
        nopeview::ui::Frame frame;
        frame.view_state = CurrentViewState(state);
        frame.status = state.status;
        frame.notice = state.notice;
        frame.commands = BuildCommands(state);

        const int first = VisibleFirstRow(state);
        const int visible = VisibleRowCount(state);
        frame.list_offset = 0.0f;

        const int end = std::min(static_cast<int>(state.items.size()), first + visible + 1);
        for (int index = first; index < end; ++index)
        {
            const ListItem& item = state.items[static_cast<std::size_t>(index)];
            nopeview::ui::ListRow row;
            row.name = item.name;
            row.selected = index == state.selected;
            row.broken = item.broken;
            row.thumbnail_id = item.thumbnail_id;

            const auto thumbnail = state.thumbnails.find(item.key);
            if (thumbnail != state.thumbnails.end() && !thumbnail->second.pixels.empty())
            {
                row.thumbnail = thumbnail->second.pixels.data();
                row.thumbnail_width = thumbnail->second.width;
                row.thumbnail_height = thumbnail->second.height;
                row.thumbnail_stride = thumbnail->second.stride;
            }

            frame.rows.push_back(std::move(row));
        }

        return frame;
    }

    void ZoomFromWheel(ShellState& state, const WPARAM wparam, const LPARAM lparam)
    {
        if (state.view == nullptr)
        {
            return;
        }

        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(state.window, &point);

        if (point.x < static_cast<int>(nopeview::ui::kListWidth))
        {
            const short delta = GET_WHEEL_DELTA_WPARAM(wparam);
            state.first_row -= (delta / WHEEL_DELTA) * 3;
            state.first_row = VisibleFirstRow(state);
            Invalidate(state);
            return;
        }

        const short delta = GET_WHEEL_DELTA_WPARAM(wparam);
        if (delta == 0)
        {
            return;
        }

        const double image_x = static_cast<double>(point.x) - nopeview::ui::kListWidth - 1.0;
        const double image_y = static_cast<double>(point.y) - nopeview::ui::kCommandBarHeight;
        const double factor = std::pow(kWheelStep, static_cast<double>(delta) / WHEEL_DELTA);
        nopeview_view_zoom_at(state.view, factor, image_x, image_y);

        UpdateStatus(state);
        Invalidate(state);
    }

    void HandleDrop(ShellState& state, const HDROP drop)
    {
        const UINT file_count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        if (file_count > 0 && DragQueryFileW(drop, 0, nullptr, 0) > 0)
        {
            const UINT length = DragQueryFileW(drop, 0, nullptr, 0);
            std::vector<wchar_t> buffer(static_cast<std::size_t>(length) + 1, L'\0');
            if (DragQueryFileW(drop, 0, buffer.data(), length + 1) == length)
            {
                const std::wstring path = FullPathOf(std::wstring(buffer.data(), length));
                std::wstring directory = ParentOf(path);
                wchar_t current[MAX_PATH] = {};
                std::size_t current_length = 0;
                if (nopeview_catalog_get_directory(state.catalog, current, std::size(current), &current_length) !=
                        NOPEVIEW_OK ||
                    Lower(current) != Lower(directory))
                {
                    ChangeDirectory(state, directory);
                }

                const std::wstring key = Lower(path);
                const auto found = std::find_if(state.items.begin(), state.items.end(),
                                                [&key](const ListItem& item)
                                                {
                                                    return item.key == key;
                                                });
                if (found != state.items.end())
                {
                    OpenIndex(state, static_cast<int>(std::distance(state.items.begin(), found)));
                }
                else
                {
                    OpenPath(state, path, HashKey(key));
                }
            }
        }

        DragFinish(drop);
    }

    void AdvanceAnimation(ShellState& state)
    {
        if (!state.animated || !state.playing || state.frame_count <= 1 || state.document == nullptr)
        {
            return;
        }

        state.frame_index = (state.frame_index + 1) % state.frame_count;

        nopeview_image_t frame{};
        frame.struct_size = sizeof(frame);
        frame.struct_version = NOPEVIEW_IMAGE_STRUCT_VERSION;
        std::uint32_t delay = 100;
        if (nopeview_document_get_frame(state.document, state.frame_index, &frame, &delay) == NOPEVIEW_OK)
        {
            state.image = frame;
            state.renderer.SetImage(&state.image);
            state.frame_delays[state.frame_index] = delay;
        }

        StartAnimation(state);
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
                    const nopeview::ui::Frame frame = BuildFrame(*state);
                    state->renderer.Draw(frame);
                }

                EndPaint(window, &paint);
                return 0;
            }
            case WM_ERASEBKGND:
                return 1;
            case WM_SIZE:
                if (state != nullptr)
                {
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
            case WM_TIMER:
                if (state != nullptr && wparam == kAnimationTimer)
                {
                    AdvanceAnimation(*state);
                }
                return 0;
            case WM_MOUSEWHEEL:
                if (state != nullptr)
                {
                    ZoomFromWheel(*state, wparam, lparam);
                }
                return 0;
            case WM_LBUTTONDOWN:
                if (state != nullptr)
                {
                    const int x = GET_X_LPARAM(lparam);
                    const int y = GET_Y_LPARAM(lparam);

                    if (y < static_cast<int>(nopeview::ui::kCommandBarHeight))
                    {
                        RECT client{};
                        GetClientRect(window, &client);
                        const std::vector<nopeview::ui::CommandButton> commands = BuildCommands(*state);
                        const float button_width = nopeview::ui::CommandButtonWidth(
                            commands.size(), static_cast<float>(client.right - client.left));
                        if (button_width > 0.0f)
                        {
                            const int index = static_cast<int>((static_cast<float>(x) - nopeview::ui::kCommandLeft) /
                                                               (button_width + nopeview::ui::kCommandGap));
                            if (index >= 0 && static_cast<std::size_t>(index) < commands.size() &&
                                static_cast<float>(x) >= nopeview::ui::kCommandLeft)
                            {
                                InvokeCommand(*state, static_cast<std::size_t>(index));
                            }
                        }
                    }
                    else if (x < static_cast<int>(nopeview::ui::kListWidth))
                    {
                        const int first = VisibleFirstRow(*state);
                        const int row =
                            first + static_cast<int>((static_cast<float>(y) - nopeview::ui::kCommandBarHeight) /
                                                     nopeview::ui::kRowHeight);
                        if (row >= 0 && static_cast<std::size_t>(row) < state->items.size())
                        {
                            OpenIndex(*state, row);
                        }
                    }
                    else if (state->view != nullptr)
                    {
                        SetCapture(window);
                        state->dragging = true;
                        state->drag_origin = POINT{x, y};
                    }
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
                if (state != nullptr && state->view != nullptr &&
                    GET_X_LPARAM(lparam) >= static_cast<int>(nopeview::ui::kListWidth))
                {
                    nopeview_view_toggle_fit_actual(state->view);
                    UpdateStatus(*state);
                    Invalidate(*state);
                }
                return 0;
            case WM_KEYDOWN:
                if (state != nullptr)
                {
                    if (wparam == VK_CONTROL)
                    {
                        state->control_down = true;
                        break;
                    }

                    const bool control = state->control_down || (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                    if (wparam == VK_ESCAPE)
                    {
                        PostMessageW(window, WM_CLOSE, 0, 0);
                        return 0;
                    }
                    if (wparam == VK_LEFT)
                    {
                        MoveSelection(*state, -1);
                        return 0;
                    }
                    if (wparam == VK_RIGHT)
                    {
                        MoveSelection(*state, 1);
                        return 0;
                    }
                    if (wparam == VK_DELETE)
                    {
                        DeleteCurrent(*state);
                        return 0;
                    }
                    if (wparam == VK_SPACE)
                    {
                        InvokeCommand(*state, 7);
                        return 0;
                    }
                    if (wparam == VK_F5)
                    {
                        RefreshList(*state);
                        Invalidate(*state);
                        return 0;
                    }
                    if (control && wparam == 'V')
                    {
                        PasteClipboard(*state);
                        return 0;
                    }
                    if (control && wparam == 'S')
                    {
                        SaveAs(*state);
                        return 0;
                    }
                    if (state->view != nullptr && (wparam == VK_OEM_4 || wparam == VK_OEM_6))
                    {
                        nopeview_view_rotate(state->view, wparam == VK_OEM_6 ? 1 : -1);
                        UpdateStatus(*state);
                        Invalidate(*state);
                        return 0;
                    }
                }
                break;
            case WM_KEYUP:
                if (state != nullptr && wparam == VK_CONTROL)
                {
                    state->control_down = false;
                    return 0;
                }
                break;
            case WM_KILLFOCUS:
                if (state != nullptr)
                {
                    state->control_down = false;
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
                    KillAnimation(*state);

                    if (state->catalog != nullptr)
                    {
                        nopeview_catalog_stop_watch(state->catalog);
                        nopeview_catalog_destroy(state->catalog);
                        state->catalog = nullptr;
                    }

                    ClosePreloads(*state);

                    if (state->token != nullptr)
                    {
                        nopeview_cancel_token_destroy(state->token);
                        state->token = nullptr;
                    }

                    if (state->view != nullptr)
                    {
                        nopeview_view_destroy(state->view);
                        state->view = nullptr;
                    }

                    CloseDocument(*state);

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

        if (nopeview_catalog_create(state.runtime, &state.catalog) != NOPEVIEW_OK || state.catalog == nullptr)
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
    state->thumbnail_size = ComputeThumbnailSize(window);
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));

    if (!state->renderer.Initialize(window) || !InitializeKernelSide(*state))
    {
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        delete state;
        DestroyWindow(window);
        UnregisterClassW(kWindowClassName, hinstance);
        return 1;
    }

    DragAcceptFiles(window, TRUE);

    /* Start on the image directory, or the working directory when none is given. */
    std::wstring start_directory;
    std::wstring start_file;
    if (initial_path != nullptr && initial_path[0] != L'\0')
    {
        const std::wstring full = FullPathOf(initial_path);
        if (IsDirectoryPath(full))
        {
            start_directory = full;
        }
        else
        {
            start_file = full;
            start_directory = ParentOf(full);
        }
    }

    if (start_directory.empty())
    {
        wchar_t current[MAX_PATH] = {};
        const DWORD length = GetCurrentDirectoryW(static_cast<DWORD>(std::size(current)), current);
        if (length > 0 && length < std::size(current))
        {
            start_directory.assign(current, length);
        }
    }

    ChangeDirectory(*state, start_directory);

    if (!start_file.empty())
    {
        const std::wstring key = Lower(start_file);
        const auto found = std::find_if(state->items.begin(), state->items.end(),
                                        [&key](const ListItem& item)
                                        {
                                            return item.key == key;
                                        });
        if (found != state->items.end())
        {
            OpenIndex(*state, static_cast<int>(std::distance(state->items.begin(), found)));
        }
        else
        {
            OpenPath(*state, start_file, HashKey(key));
        }
    }

    CenterOnPrimaryWorkArea(window, window_width, window_height);
    ShowWindow(window, show_command);
    UpdateWindow(window);
    UpdateLayout(*state);

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    UnregisterClassW(kWindowClassName, hinstance);
    return static_cast<int>(message.wParam);
}
