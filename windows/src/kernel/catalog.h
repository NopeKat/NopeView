#ifndef NOPEVIEW_KERNEL_CATALOG_H
#define NOPEVIEW_KERNEL_CATALOG_H

/*
 * Catalog internals: the scanned entry list, the directory watcher and the two
 * level thumbnail cache. The public surface lives in nopeview_catalog.h.
 */

#include <atomic>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "event.h"
#include "kernel_internal.h"

namespace nopeview::kernel
{

    struct CatalogEntry
    {
        std::wstring name;
        std::wstring path;
        std::uint32_t flags = 0;
        std::uint64_t file_size = 0;
        std::uint64_t modified_time = 0;
        std::int32_t format = NOPEVIEW_FORMAT_UNKNOWN;
    };

    struct Thumbnail
    {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t stride = 0;
        std::vector<std::uint8_t> pixels;
    };

    struct CatalogState
    {
        mutable std::mutex mutex;
        std::wstring directory;
        std::vector<CatalogEntry> entries;
        nopeview_catalog_options_t options{};
        std::uint64_t generation = 0;

        std::mutex broken_mutex;
        std::unordered_set<std::wstring> broken;

        std::mutex watch_mutex;
        struct Watch* watch = nullptr;

        std::mutex cache_mutex;
        std::unordered_map<std::uint64_t, std::shared_ptr<Thumbnail>> memory_cache;
        std::list<std::uint64_t> lru;
        std::unordered_set<std::uint64_t> in_flight;
        std::uint64_t memory_bytes = 0;
        std::uint64_t memory_limit = 0;
        std::uint64_t disk_bytes = 0;
        std::uint64_t disk_limit = 0;
        std::wstring disk_directory;
        bool disk_measured = false;
        std::shared_ptr<Thumbnail> last_borrowed;

        std::atomic<bool> stopped{false};

        ~CatalogState();
    };

} // namespace nopeview::kernel

/* The catalog handle: a magic word plus the shared state tasks may outlive. */
struct nopeview_catalog
{
    std::uint32_t magic = nopeview::kernel::kCatalogMagic;
    std::shared_ptr<nopeview::kernel::CatalogState> state;
};

#endif /* NOPEVIEW_KERNEL_CATALOG_H */
