#include <cassert>
#include "video_core/amdgpu/lbppc_cp_watch.h"
#include "video_core/renderer_vulkan/vk_wait_diagnostics.h"

int main() {
    Vulkan::WaitDiagnostics stats;
    stats.Add("texture", 81, 10, 30);
    stats.Add("texture", 81, 20, 40);
    stats.Add("present", 506, 0, 5);
    auto rows = stats.Take();
    assert(rows[0].calls == 2 && rows[0].submit_ns == 30 && rows[0].wait_ns == 70);
    assert(rows[0].max_wait_ns == 40 && rows[1].calls == 1);
    assert(stats.Take()[0].calls == 0);
    for (unsigned i = 0; i < 100; ++i) stats.Add("many", i, 1, 2);
    rows = stats.Take();
    unsigned calls = 0;
    for (const auto& row : rows) calls += row.calls;
    assert(calls == 100);

    // The submit gate's release (Liverpool::IsStuck): only a queue long in a wait the guest must end counts.
    using namespace LbppcCpWatch;
    assert(!WaitedFor(1, 50, ~0ull));
    Begin(1, Kind::WaitRegMem, 1, 0, 0, 0, 3);
    const u64 start = slots[1].start_ns;
    assert(!WaitedFor(1, 50, start + 49) && WaitedFor(1, 50, start + 50));
    assert(!WaitedFor(1, 50, start - 1));
    End(1);
    assert(!WaitedFor(1, 50, start + 50));
    Begin(1, Kind::VoLabel, 1, 0, 0, 0, 3);
    assert(!WaitedFor(1, 50, slots[1].start_ns + 50));
    assert(!WaitedFor(NumSlots, 50, ~0ull));
}
