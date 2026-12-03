// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3 F83 SCAN (LBP3_F83_SCAN=1): once, on a background thread, scan the guest's host-readable
// memory for a constant-buffer value (exact, or the same direction scaled to x0 = 1) and then
// print the values at the hits every 500 ms for LBP3_F83_SCAN_SECONDS (90).
#pragma once

#include <cstdint>
#include <cstdlib>

#include "common/types.h"

namespace Lbp3F83 {
void StartScan(const float* values, u32 count, uintptr_t exclude);
}
