#pragma once
#include <stdint.h>
/* Whether a memory word holds text: 4 printable bytes in a row, or 4 UTF-16 characters. The fault report leaves such
 * words out: players post their logs, and scripts/log_privacy.py can't find a name or a token written as hex. */
static inline int fault_word_is_text(uint64_t word) {
    int run=0, wide=0;
    for (int i=0; i<8; ++i) {
        const unsigned byte=(unsigned)(word>>(i*8))&0xff;
        const int printable=byte>=0x20 && byte<0x7f;
        run=printable ? run+1 : 0;
        if (run==4) return 1;
        wide+=i%2 ? byte==0 : printable;
    }
    return wide==8;
}
