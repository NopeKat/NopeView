#ifndef NOPEVIEW_KERNEL_DECODE_H
#define NOPEVIEW_KERNEL_DECODE_H

/*
 * WIC decoding: extension whitelist first, header sniffing second, EXIF
 * orientation applied, output normalised to premultiplied BGRA8.
 */

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "nopeview/nopeview.h"
#include "task.h"

namespace nopeview::kernel
{

    struct DecodedImage
    {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t stride = 0;
        std::uint64_t file_size = 0;
        std::int32_t orientation = 1;
        nopeview_image_format_t format = NOPEVIEW_FORMAT_UNKNOWN;
        std::vector<std::uint8_t> pixels;
    };

    /* Container recognised from the file name alone; UNKNOWN when not whitelisted. */
    nopeview_image_format_t FormatFromExtension(const wchar_t* path);

    /* Container recognised from the first bytes of the file; UNKNOWN when unknown. */
    nopeview_image_format_t FormatFromHeader(const std::uint8_t* header, std::size_t size);

    /*
     * Maps an EXIF orientation (1-8) onto the operations needed to display the
     * image upright. Values outside 1-8 are treated as 1.
     */
    bool DescribeOrientation(std::int32_t orientation, bool* mirror_horizontal, bool* mirror_vertical, bool* swap_axes);

    /* Decodes the file on the calling thread; checks cancel between the heavy steps. */
    nopeview_result_t DecodeFile(const std::wstring& path,
                                 const std::shared_ptr<CancelState>& cancel,
                                 DecodedImage* out_image);

    /* ASCII name of a container, for logs. */
    const char* FormatName(nopeview_image_format_t format);

} // namespace nopeview::kernel

#endif /* NOPEVIEW_KERNEL_DECODE_H */
