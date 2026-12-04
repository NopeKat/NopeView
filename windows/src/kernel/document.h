#ifndef NOPEVIEW_KERNEL_DOCUMENT_H
#define NOPEVIEW_KERNEL_DOCUMENT_H

/*
 * Document handle: one decoded image plus its metadata. The pixels are
 * immutable once the decode finished, so readers need no lock.
 */

#include <cstdint>
#include <utility>

#include "decode.h"
#include "kernel_internal.h"

struct nopeview_document
{
    explicit nopeview_document(nopeview::kernel::DecodedImage&& decoded) : image(std::move(decoded))
    {
    }

    std::uint32_t magic = nopeview::kernel::kDocumentMagic;
    nopeview::kernel::DecodedImage image;
};

namespace nopeview::kernel
{

    /* Takes ownership of the decoded pixels and returns the handle. */
    nopeview_document_t CreateDocument(DecodedImage&& image);

    bool IsLiveDocument(nopeview_document_t document);

} // namespace nopeview::kernel

#endif /* NOPEVIEW_KERNEL_DOCUMENT_H */
