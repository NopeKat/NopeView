#ifndef NOPEVIEW_KERNEL_DOCUMENT_H
#define NOPEVIEW_KERNEL_DOCUMENT_H

/*
 * Document handle: one decoded image plus its metadata. The pixels are
 * immutable once the decode finished, so readers need no lock.
 */

#include <cstdint>
#include <utility>
#include <vector>

#include "decode.h"
#include "kernel_internal.h"

struct nopeview_document
{
    explicit nopeview_document(nopeview::kernel::DecodedImage&& decoded) : image(std::move(decoded))
    {
        delays.push_back(0);
    }

    explicit nopeview_document(nopeview::kernel::DecodedAnimation&& animation)
    {
        if (!animation.frames.empty())
        {
            image = std::move(animation.frames.front());
            for (std::size_t index = 1; index < animation.frames.size(); ++index)
            {
                extra_frames.push_back(std::move(animation.frames[index]));
            }
        }

        delays = std::move(animation.delays_ms);
        if (delays.empty())
        {
            delays.push_back(0);
        }
    }

    /* Frame 0 is image; the rest follow in order. */
    const nopeview::kernel::DecodedImage* FrameAt(const std::uint32_t index) const
    {
        if (index == 0)
        {
            return &image;
        }

        const std::size_t extra = static_cast<std::size_t>(index) - 1;
        return extra < extra_frames.size() ? &extra_frames[extra] : nullptr;
    }

    std::uint32_t FrameCount() const
    {
        return static_cast<std::uint32_t>(1 + extra_frames.size());
    }

    std::uint32_t magic = nopeview::kernel::kDocumentMagic;
    nopeview::kernel::DecodedImage image;
    std::vector<nopeview::kernel::DecodedImage> extra_frames;
    std::vector<std::uint32_t> delays;
};

namespace nopeview::kernel
{

    /* Takes ownership of the decoded pixels and returns the handle. */
    nopeview_document_t CreateDocument(DecodedImage&& image);

    /* Takes ownership of every animation frame; frame 0 becomes the still image. */
    nopeview_document_t CreateDocument(DecodedAnimation&& animation);

    bool IsLiveDocument(nopeview_document_t document);

} // namespace nopeview::kernel

#endif /* NOPEVIEW_KERNEL_DOCUMENT_H */
