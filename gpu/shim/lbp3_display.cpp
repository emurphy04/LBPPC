// SPDX-License-Identifier: GPL-2.0-or-later
#include "lbp3_display.h"

#include <mutex>
#include <utility>

namespace Lbp3Display {

namespace {
std::mutex mutex;
State current;
} // namespace

void Publish(State state) {
    std::scoped_lock lock{mutex};
    current = std::move(state);
}

State Snapshot() {
    std::scoped_lock lock{mutex};
    return current;
}

} // namespace Lbp3Display
