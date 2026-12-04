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

    /* Follows a .lnk file link; a path that is not a link is copied unchanged (#0112). */
    bool ResolveFileLink(const std::wstring& path, std::wstring* out_path);

    /*
     * Maps an EXIF orientation (1-8) onto the operations needed to display the
     * image upright. Values outside 1-8 are treated as 1.
     */
    bool DescribeOrientation(std::int32_t orientation, bool* mirror_horizontal, bool* mirror_vertical, bool* swap_axes);

    /* One decoded animation: frame 0 is also the still picture of the document. */
    struct DecodedAnimation
    {
        std::vector<DecodedImage> frames;
        std::vector<std::uint32_t> delays_ms;
    };

    /* Decodes the file on the calling thread; checks cancel between the heavy steps. */
    nopeview_result_t DecodeFile(const std::wstring& path,
                                 const std::shared_ptr<CancelState>& cancel,
                                 DecodedImage* out_image);

    /* Decodes every frame of an animated GIF and the still frame of other formats. */
    nopeview_result_t DecodeAnimationFile(const std::wstring& path,
                                          const std::shared_ptr<CancelState>& cancel,
                                          DecodedAnimation* out_animation);

    /* Decodes bytes that are already in memory, used for clipboard pictures. */
    nopeview_result_t DecodeMemory(const void* data, std::size_t size, DecodedImage* out_image);

    /* Decodes and scales one file down to a thumbnail without keeping the full frame. */
    nopeview_result_t CreateThumbnail(const std::wstring& path, std::uint32_t max_size, DecodedImage* out_image);

    /* Writes one premultiplied BGRA image as PNG, straightening the alpha first. */
    nopeview_result_t EncodePng(const std::wstring& path, const DecodedImage& image);

    /* ASCII name of a container, for logs. */
    const char* FormatName(nopeview_image_format_t format);

} // namespace nopeview::kernel

#endif /* NOPEVIEW_KERNEL_DECODE_H */
