// Regression: a pending readback (read watcher) must deny every access. Read denied with write
// allowed is an invalid protection on Windows and would let the CPU write before the readback.
// (lbppc merge G1b: their test used the removed AddDelta<delta, is_read>(); rewritten for the
// PageOp form of page_state.h, same cases.)
#include <cassert>
#include "video_core/page_state.h"

using Core::MemoryPermission;
using VideoCore::PageOp;
using VideoCore::PageState;

namespace {
MemoryPermission Read(PageState& state, PageOp op) {
    return state.Update(PageOp::None, false, op, true);
}
MemoryPermission Write(PageState& state, PageOp op) {
    return state.Update(op, true);
}
} // namespace

int main() {
    PageState state{};
    assert(state.Perms() == MemoryPermission::ReadWrite);

    assert(Read(state, PageOp::Track) == MemoryPermission::None);
    assert(Read(state, PageOp::Untrack) == MemoryPermission::ReadWrite);

    // LBP3_STALE_READBACK: a pending copy is a write watcher, so CPU reads stay allowed.
    assert(Write(state, PageOp::Track) == MemoryPermission::Read);
    for (int i = 1; i <= 65; ++i) {
        assert(Read(state, PageOp::Track) == MemoryPermission::None);
        assert(state.num_read_watchers == i);
    }
    for (int i = 64; i >= 0; --i) {
        const auto perms = Read(state, PageOp::Untrack);
        assert(state.num_read_watchers == i);
        assert(i == 0 || perms == MemoryPermission::None);
    }
    assert(state.Perms() == MemoryPermission::Read);
    assert(Write(state, PageOp::Untrack) == MemoryPermission::ReadWrite);
    // Updating neither side changes nothing.
    assert(state.Update(PageOp::Track, false, PageOp::Track, false) == MemoryPermission::ReadWrite);
    assert(state.num_read_watchers == 0 && state.num_write_watchers == 0);
}
