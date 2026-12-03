// lbppc (0.2.0-beta2): the LBPPC_FILL_SYNC_SKIP rule (image_sync_skip.h). No GPU.
// ninja -C out/gpu image-sync-skip-test, then run it.
#include <cassert>
#include <cstdio>
#include "video_core/texture_cache/image_sync_skip.h"

using VideoCore::ImageId;
using VideoCore::ImageSyncSkip;
using VideoCore::ImageSyncSkipLeavesOut;

int main() {
    // No skip: nothing is left out.
    const ImageSyncSkip none{};
    assert(!ImageSyncSkipLeavesOut(none, true, ImageId{1}, 0x1000, 0x100));
    assert(!ImageSyncSkipLeavesOut(none, false, ImageId{1}, 0x1000, 0x100));

    // Full-mask fill of [0x1000, 0x2000): images wholly inside are not written back, but still
    // reload; images reaching outside are written back (their outside bytes stay theirs).
    ImageSyncSkip full{};
    full.inside_address = 0x1000;
    full.inside_size = 0x1000;
    assert(ImageSyncSkipLeavesOut(full, true, ImageId{1}, 0x1000, 0x1000));  // exactly the range
    assert(ImageSyncSkipLeavesOut(full, true, ImageId{2}, 0x1800, 0x800));   // tail inside
    assert(!ImageSyncSkipLeavesOut(full, false, ImageId{1}, 0x1000, 0x1000)); // still reloads
    assert(!ImageSyncSkipLeavesOut(full, true, ImageId{3}, 0x0800, 0x1000)); // starts before
    assert(!ImageSyncSkipLeavesOut(full, true, ImageId{4}, 0x1800, 0x1000)); // ends after
    assert(!ImageSyncSkipLeavesOut(full, true, ImageId{5}, 0x0000, 0x4000)); // larger image

    // Masked fill applied to image 7: neither written back nor reloaded; others as usual.
    ImageSyncSkip masked{};
    masked.image = ImageId{7};
    assert(ImageSyncSkipLeavesOut(masked, true, ImageId{7}, 0x1000, 0x1000));
    assert(ImageSyncSkipLeavesOut(masked, false, ImageId{7}, 0x1000, 0x1000));
    assert(!ImageSyncSkipLeavesOut(masked, true, ImageId{8}, 0x1000, 0x1000));
    assert(!ImageSyncSkipLeavesOut(masked, false, ImageId{8}, 0x1000, 0x1000));

    std::puts("image-sync-skip-test: all passed");
    return 0;
}
