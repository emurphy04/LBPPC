/* render pipeline P3.1d: the draw-list sort guard's rule as a pure function (no game data, no I/O), shared by
 * src/probe.c (the hook at spu.prx 0x9475) and tests/test_p31d_sort_guard.c (synthetic lists).
 *
 * A list: count u32 keys (floats) and count u32 values. A value 0x1000xxxx or 0x0fffffff is a fill entry (FLT_MAX
 * key, put there before the sort; 0x0fffffff was found by p31d-rB1-01's census, about 11 a list, all unpaired, and
 * made fill by Ethan's decision 25); any other value is a real entry: a shape index with the flag 0x8000 on one of
 * its two markers.
 * The flag set is the start marker (the job at spu.prx 0x66680 links on it), the flag clear the end marker (that job
 * unlinks on it: 2026-11-19, step 1 (b) of the P3.1d row). After the sort, the 1e20 / 0x66666666 padding takes the
 * top places, so every real key must stay below 1e20 and every fill key must stay FLT_MAX.
 *
 * Only entries with (key & 0x7fffffff) >= 1e19 are looked at (NaN, either infinity, magnitude >= 1e19):
 *   fill entry: FLT_MAX is left alone, anything else becomes FLT_MAX;
 *   value 0x66666666: left alone, counted;
 *   real, key >= 1e19 (finite, +infinity, FLT_MAX): L (1e19) on a start marker, L+ (the next float) on an end;
 *   real, NaN: next to its partner (value ^ 0x8000): just below a partner end's key / just above a partner start's,
 *     when the partner's key is a number below 1e19 in magnitude or a low key (<= -1e19; -infinity itself is
 *     used as it is); else (no partner, or the partner NaN or clamped) L on a start, L+ on an end;
 *   real, key <= -1e19 or -infinity: left alone, counted (low).
 * fix = 0 runs the same scan without writing ("seen, not fixed"). */
#ifndef P31D_SORT_GUARD_H
#define P31D_SORT_GUARD_H
#include <stdint.h>
#include <stdlib.h>

enum { P31D_L=0x5f0ac723u, P31D_LPLUS=0x5f0ac724u, P31D_FLT_MAX=0x7f7fffffu, P31D_INF=0x7f800000u,
       P31D_1E20=0x60ad78ecu, P31D_PAD_VALUE=0x66666666u, P31D_FILL_0FFF=0x0fffffffu };
enum { P31D_LINE_NAN, P31D_LINE_BIG, P31D_LINE_FILL };

typedef struct {
    uint32_t nan, big_finite, big_inf, big_max, low, fill, padding_values, unpaired;
    uint32_t fill_1000, fill_0fff; /* fill entries seen, by kind (any key) */
    uint32_t unpaired_max; /* unpaired real entries whose key was FLT_MAX before the guard */
    uint32_t pairs, end_clear_larger; /* among pairs with both keys numbers below 1e19 in magnitude */
    uint32_t big_max_most, unpaired_most; /* the most in one list */
    uint32_t census_skipped; /* lists too long for the pair census */
} P31dSortCounts;

/* one line per entry changed (or, with fix = 0, that would be): kind, index, count, key before, value, key after */
typedef void (*P31dSortLine)(void *ctx, int kind, uint32_t i, uint32_t n, uint32_t was, uint32_t value, uint32_t now);

static inline int p31d_is_fill(uint32_t value) {
    return (value & 0xffff0000u)==0x10000000u || value==P31D_FILL_0FFF;
}
static inline int p31d_is_nan(uint32_t key) { return (key & 0x7fffffffu)>0x7f800000u; }
static inline int p31d_is_end(uint32_t value) { return !(value & 0x8000u); }
static inline uint32_t p31d_below(uint32_t b) {
    if ((b & 0x7fffffffu)==0) return 0x80000001u;
    return b & 0x80000000u ? b+1 : b-1;
}
static inline uint32_t p31d_above(uint32_t b) {
    if ((b & 0x7fffffffu)==0) return 0x00000001u;
    return b & 0x80000000u ? b-1 : b+1;
}

/* a NaN real entry's replacement: next to its partner where the partner has a usable key */
static inline uint32_t p31d_nan_key(const uint32_t *key, const uint32_t *value, uint32_t n, uint32_t i) {
    const int end=p31d_is_end(value[i]);
    const uint32_t partner=value[i] ^ 0x8000u;
    for (uint32_t k=0;k<n;++k) {
        if (k==i || value[k]!=partner) continue;
        const uint32_t p=key[k];
        if (p31d_is_nan(p)) break;
        const int low=(p & 0x80000000u) && (p & 0x7fffffffu)>=P31D_L;
        if ((p & 0x7fffffffu)>=P31D_L && !low) break; /* the partner is big or clamped */
        if (end) return p31d_above(p);
        return p==0xff800000u ? p : p31d_below(p);
    }
    return end ? P31D_LPLUS : P31D_L;
}

/* the pair census: unpaired real values, and which marker has the larger key */
static inline void p31d_census(const uint32_t *key, const uint32_t *value, uint32_t n, P31dSortCounts *c) {
    enum { SLOTS=4096 }; /* the hash below takes the top 12 bits */
    /* slot: value+1, 0 = empty; at: its index. Off the game's stack, and taken from the heap the first time a thread
       gets here, so a thread that never sorts (every thread, with the guard off) carries no 32 KiB TLS block */
    static _Thread_local uint32_t *table;
    if (n>SLOTS/2) { ++c->census_skipped; return; }
    if (!table && !(table=(uint32_t *)malloc(2*SLOTS*sizeof(*table)))) { ++c->census_skipped; return; }
    uint32_t *const slot=table, *const at=table+SLOTS;
    for (uint32_t s=0;s<SLOTS;++s) slot[s]=0;
    for (uint32_t i=0;i<n;++i) {
        if (p31d_is_fill(value[i]) || value[i]==P31D_PAD_VALUE) continue;
        uint32_t s=(value[i]*0x9E3779B1u)>>20;
        while (slot[s] && slot[s]!=value[i]+1) s=(s+1)&(SLOTS-1);
        if (!slot[s]) { slot[s]=value[i]+1; at[s]=i; }
    }
    uint32_t unpaired=0;
    for (uint32_t i=0;i<n;++i) {
        if (p31d_is_fill(value[i]) || value[i]==P31D_PAD_VALUE) continue;
        const uint32_t partner=value[i] ^ 0x8000u;
        uint32_t s=(partner*0x9E3779B1u)>>20;
        while (slot[s] && slot[s]!=partner+1) s=(s+1)&(SLOTS-1);
        if (!slot[s]) { ++unpaired; c->unpaired_max+=key[i]==P31D_FLT_MAX; continue; }
        if (p31d_is_end(value[i])) continue; /* each pair once, from its start */
        const uint32_t a=key[i], b=key[at[s]];
        if (p31d_is_nan(a) || p31d_is_nan(b) || (a & 0x7fffffffu)>=P31D_L || (b & 0x7fffffffu)>=P31D_L) continue;
        float fa, fb;
        __builtin_memcpy(&fa,&a,4);
        __builtin_memcpy(&fb,&b,4);
        ++c->pairs;
        c->end_clear_larger+=fb>fa;
    }
    c->unpaired+=unpaired;
    if (unpaired>c->unpaired_most) c->unpaired_most=unpaired;
}

static inline void p31d_sort_rule(uint32_t *key, const uint32_t *value, uint32_t n, int fix, P31dSortCounts *c,
                                   P31dSortLine line, void *ctx) {
    uint32_t big_max=0;
    p31d_census(key,value,n,c); /* on the keys as the game left them, so seen and fixed count the same */
    for (uint32_t i=0;i<n;++i) {
        const uint32_t k=key[i], v=value[i];
        c->fill_1000+=(v & 0xffff0000u)==0x10000000u;
        c->fill_0fff+=v==P31D_FILL_0FFF;
        if ((k & 0x7fffffffu)<P31D_L) continue;
        if (p31d_is_fill(v)) {
            if (k==P31D_FLT_MAX) continue;
            ++c->fill;
            if (line) line(ctx,P31D_LINE_FILL,i,n,k,v,P31D_FLT_MAX);
            if (fix) key[i]=P31D_FLT_MAX;
            continue;
        }
        if (v==P31D_PAD_VALUE) { ++c->padding_values; continue; }
        if (p31d_is_nan(k)) {
            const uint32_t now=p31d_nan_key(key,value,n,i);
            ++c->nan;
            if (line) line(ctx,P31D_LINE_NAN,i,n,k,v,now);
            if (fix) key[i]=now;
            continue;
        }
        if (k & 0x80000000u) { ++c->low; continue; }
        if (k==P31D_INF) ++c->big_inf;
        else if (k==P31D_FLT_MAX) { ++c->big_max; ++big_max; }
        else ++c->big_finite;
        const uint32_t now=p31d_is_end(v) ? P31D_LPLUS : P31D_L;
        if (line) line(ctx,P31D_LINE_BIG,i,n,k,v,now);
        if (fix) key[i]=now;
    }
    if (big_max>c->big_max_most) c->big_max_most=big_max;
}
#endif
