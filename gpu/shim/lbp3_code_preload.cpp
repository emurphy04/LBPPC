// The program's own code and constants (about 21 MB) are read into memory when it starts. Windows reads them from the disk
// page by page, the first time each part is used; from a slow or busy disk that stopped the picture in the middle of play.
// LBPPC_PRELOAD_CODE=0: as before.
#include "lbp3_code_preload.h"
#ifdef _WIN32
#include <windows.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>

void Lbp3PreloadCode() {
    if (const char* e = std::getenv("LBPPC_PRELOAD_CODE"); e && e[0] == '0') {
        return;
    }
    std::thread([] {
        const auto start = std::chrono::steady_clock::now();
        const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        const auto* s = IMAGE_FIRST_SECTION(nt);
        size_t all = 0;
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
            // Not the debug information of a development build, and not what is written to anyway.
            if ((s[i].Characteristics & (IMAGE_SCN_MEM_DISCARDABLE | IMAGE_SCN_MEM_WRITE)) || !(s[i].Characteristics & IMAGE_SCN_MEM_READ)) {
                continue;
            }
            const uint8_t* const p = base + s[i].VirtualAddress;
            const size_t n = s[i].Misc.VirtualSize;
            WIN32_MEMORY_RANGE_ENTRY range{const_cast<uint8_t*>(p), n};
            PrefetchVirtualMemory(GetCurrentProcess(), 1, &range, 0); // in large pieces; only a hint, so every page is touched too
            for (size_t k = 0; k < n; k += 4096) {
                static_cast<void>(*static_cast<const volatile uint8_t*>(p + k));
            }
            all += n;
        }
        std::printf("Code preload: %.1f MB in %.0f ms\n", all / 1e6,
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }).detach();
}
#else
void Lbp3PreloadCode() {}
#endif
