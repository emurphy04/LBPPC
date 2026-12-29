// SPDX-License-Identifier: GPL-2.0-or-later
// Tests that link the real runtime (Windows) but not probe.c: the two probe.c services the runtime calls (weak: a
// test may define its own).
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
__attribute__((weak)) void runtime_restart(void) { abort(); }
__attribute__((weak)) int runtime_sfo_value(const char *path, const char *key, char *text, size_t text_size, uint32_t *number) {
    (void)path; (void)key; (void)number;
    if (text && text_size) text[0] = 0;
    return 0; // no param.sfo in tests
}
// No pool near the image in tests: the 60 fps hooks search (runtime_lbp3_60fps.c alloc_near).
__attribute__((weak)) void *runtime_hook_memory(size_t bytes) { (void)bytes; return NULL; }
// The texture cache's #43 diagnostics (LBPPC_VOLUME_WATCH / read trap) call these probe.c functions.
__attribute__((weak)) void lbppc_watch_set(uint64_t address) { (void)address; }
__attribute__((weak)) void lbppc_read_trap_set(uint64_t address, uint64_t size) { (void)address; (void)size; }
__attribute__((weak)) uint64_t lbppc_game_base(void) { return 0; }
