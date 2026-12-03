// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (0.2.0-beta2, LBPPC_FILL_SYNC_SKIP): what a surface fill makes BufferWriteImageSync's work unnecessary
// for. Header-only so tests/test_image_sync_skip.cpp can check the rule without a GPU.

#pragma once

#include "common/types.h"
#include "video_core/texture_cache/types.h"

namespace VideoCore {

/// What TextureCache::ImagesUnderBufferWrite leaves out for the fill's own destination binding.
struct ImageSyncSkip {
    VAddr inside_address = 0; ///< full-mask fill: images wholly inside are not written back
    u64 inside_size = 0;
    ImageId image{}; ///< masked fill applied to this image (F81): neither written back nor reloaded
};

/// True when the image is left out: `write_back` = the list of images to write back before the
/// write (false: the list to reload after it).
inline bool ImageSyncSkipLeavesOut(const ImageSyncSkip& skip, bool write_back, ImageId id,
                                   VAddr image_address, u64 image_size) {
    if (skip.image && id == skip.image) {
        return true;
    }
    // A full-mask fill writes every byte of an image wholly inside its range: what the image
    // held before is overwritten, so writing it back first is wasted. It still reloads after
    // (F36 turns that reload into a clear).
    return write_back && skip.inside_size != 0 && image_address >= skip.inside_address &&
           image_address + image_size <= skip.inside_address + skip.inside_size;
}

} // namespace VideoCore
