#ifndef NOPEVIEW_KERNEL_INTERNAL_H
#define NOPEVIEW_KERNEL_INTERNAL_H

/* Internal kernel declarations. Never included by the UI shell, the host or tests. */

#include <cstddef>
#include <cstdint>
#include <string>

#include "nopeview/nopeview.h"

namespace nopeview::kernel
{

    /* Stored in every live handle so a stale or foreign pointer is rejected. */
    inline constexpr std::uint32_t kRuntimeMagic = 0x4E505652U;  /* "NPVR" */
    inline constexpr std::uint32_t kDocumentMagic = 0x4E505644U; /* "NPVD" */
    inline constexpr std::uint32_t kViewMagic = 0x4E505657U;     /* "NPVW" */
    inline constexpr std::uint32_t kPoolMagic = 0x4E505650U;     /* "NPVP" */
    inline constexpr std::uint32_t kQueueMagic = 0x4E505651U;    /* "NPVQ" */
    inline constexpr std::uint32_t kTokenMagic = 0x4E505654U;    /* "NPVT" */
    inline constexpr std::uint32_t kCatalogMagic = 0x4E505643U;  /* "NPVC" */

} // namespace nopeview::kernel

/* Definition of the opaque handle that nopeview.h only forward declares. */
struct nopeview_runtime
{
    std::uint32_t magic = nopeview::kernel::kRuntimeMagic;
};

namespace nopeview::kernel
{

    /*
     * Records the failure reported later by nopeview_get_error() and
     * nopeview_get_last_error_code(). The record is per thread, so concurrent callers
     * never overwrite each other.
     */
    void RecordError(nopeview_result_t code, const wchar_t* message);
    void RecordError(nopeview_result_t code, std::wstring message);

    /* Clears the per thread error record after a successful call. */
    void ResetError();

    nopeview_result_t LastErrorCode();
    const std::wstring& LastErrorMessage();

    /* Copies the last error message into a caller buffer; see nopeview_get_error(). */
    nopeview_result_t CopyLastError(wchar_t* buffer, std::size_t capacity);

} // namespace nopeview::kernel

#endif /* NOPEVIEW_KERNEL_INTERNAL_H */
