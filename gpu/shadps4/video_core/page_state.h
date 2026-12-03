// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <utility>

#include "common/assert.h"
#include "common/types.h"
#include "core/address_space.h"
#include "video_core/page_manager.h"

namespace VideoCore {

struct PageState {
    u8 num_write_watchers;
    u8 num_read_watchers;

    Core::MemoryPermission WritePerm() const noexcept {
        return num_write_watchers == 0 ? Core::MemoryPermission::Write
                                       : Core::MemoryPermission::None;
    }

    Core::MemoryPermission ReadPerm() const noexcept {
        return num_read_watchers == 0 ? Core::MemoryPermission::Read
                                      : Core::MemoryPermission::None;
    }

    Core::MemoryPermission Perms() const noexcept {
        // A pending readback must block writes too, until its GPU version reaches RAM.
        return num_read_watchers != 0 ? Core::MemoryPermission::None
                                     : ReadPerm() | WritePerm();
    }

    /// Applies watcher changes and returns the new permissions (upstream #5100 PageOp form).
    /// Read watchers count image and buffer readbacks, so more than one can exist per page.
    constexpr Core::MemoryPermission Update(PageOp write_op, bool update_write = true,
                                            PageOp read_op = PageOp::None,
                                            bool update_read = false) {
        if (update_read) {
            if (read_op == PageOp::Track) {
                ASSERT_MSG(num_read_watchers < 255, "Too many watchers");
            } else if (read_op == PageOp::Untrack) {
                ASSERT_MSG(num_read_watchers > 0, "Not enough watchers");
            }
            num_read_watchers += std::to_underlying(read_op);
        }
        if (update_write) {
            if (write_op == PageOp::Track) {
                ASSERT_MSG(num_write_watchers < 255, "Too many watchers");
            } else if (write_op == PageOp::Untrack) {
                ASSERT_MSG(num_write_watchers > 0, "Not enough watchers");
            }
            num_write_watchers += std::to_underlying(write_op);
        }
        return Perms();
    }
};

} // namespace VideoCore
