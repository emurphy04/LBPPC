/* render pipeline P3.1d: the sort guard's rule (src/p31d_sort_guard.h) on made-up lists. No game data.
 * Build and run (MSYS2 CLANG64): clang -std=c11 -O2 -Wall -Wextra -Werror -Isrc tests/test_p31d_sort_guard.c
 *   -o out/p31d-sort-guard-test.exe && out/p31d-sort-guard-test.exe */
#include <stdio.h>
#include <string.h>
#include "p31d_sort_guard.h"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { ++failures; printf("FAIL %s: ", name); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t bits(float f) { uint32_t b; memcpy(&b,&f,4); return b; }
static float num(uint32_t b) { float f; memcpy(&f,&b,4); return f; }
enum { NAN_Q=0x7fc00000u, NAN_NEG=0xffc00000u, BIG=0x6258d727u /* 1e21 */, LOW=0xe258d727u /* -1e21 */ };

static int lines;
static void count_line(void *ctx, int kind, uint32_t i, uint32_t n, uint32_t was, uint32_t value, uint32_t now) {
    (void)ctx; (void)kind; (void)i; (void)n; (void)was; (void)value; (void)now;
    ++lines;
}

/* the checks every fixed list must pass: real keys below 1e20 (NaN gone), fill keys FLT_MAX, no start after its end
 * where the start was not after its end before (or one of the two was NaN or big) */
static void after_checks(const char *name, const uint32_t *before, const uint32_t *key, const uint32_t *value, uint32_t n) {
    for (uint32_t i=0;i<n;++i) {
        if (value[i]==P31D_PAD_VALUE) continue;
        if (p31d_is_fill(value[i])) {
            CHECK(key[i]==P31D_FLT_MAX,"fill %u key 0x%08x",i,key[i]);
            continue;
        }
        CHECK(!p31d_is_nan(key[i]),"real %u still NaN",i);
        CHECK((key[i] & 0x80000000u) || key[i]<P31D_1E20,"real %u key 0x%08x not below 1e20",i,key[i]);
        if (p31d_is_end(value[i])) continue;
        for (uint32_t k=0;k<n;++k) {
            if (value[k]!=(value[i] ^ 0x8000u)) continue;
            /* the game's own order (a big start over a good end) is kept, not made */
            const int bad_before=!p31d_is_nan(before[i]) && !p31d_is_nan(before[k]) && num(before[i])>num(before[k]);
            CHECK(bad_before || num(key[i])<num(key[k]),"start %u (0x%08x) not before its end %u (0x%08x)",i,key[i],k,key[k]);
        }
    }
}

/* runs the guard on a copy; returns the counts; checks the not-fixed run leaves the list bit-identical */
static P31dSortCounts run(const char *name, uint32_t *key, const uint32_t *value, uint32_t n) {
    uint32_t before[64], seen[64];
    memcpy(before,key,4*n);
    memcpy(seen,key,4*n);
    P31dSortCounts c0={0}, c={0};
    lines=0;
    p31d_sort_rule(seen,value,n,0,&c0,count_line,NULL);
    const int seen_lines=lines;
    CHECK(!memcmp(seen,before,4*n),"seen, not fixed changed the list");
    lines=0;
    p31d_sort_rule(key,value,n,1,&c,count_line,NULL);
    CHECK(lines==seen_lines,"lines %d fixed, %d seen",lines,seen_lines);
    CHECK(c.nan==c0.nan && c.big_finite==c0.big_finite && c.big_inf==c0.big_inf && c.big_max==c0.big_max &&
          c.low==c0.low && c.fill==c0.fill && c.padding_values==c0.padding_values && c.unpaired==c0.unpaired &&
          c.fill_1000==c0.fill_1000 && c.fill_0fff==c0.fill_0fff && c.unpaired_max==c0.unpaired_max &&
          c.pairs==c0.pairs && c.end_clear_larger==c0.end_clear_larger,
          "counts differ between seen and fixed");
    after_checks(name,before,key,value,n);
    return c;
}

/* a base list: 6 shapes (start 0x80xx, end 0x00xx) with ordered keys, and 4 fill entries among them */
static uint32_t n_base;
static void base(uint32_t *key, uint32_t *value) {
    uint32_t n=0;
    for (uint32_t s=0;s<6;++s) {
        value[n]=0x8000u | (0x40+s); key[n++]=bits(10.0f*(float)s-20.0f);
        if (s%2) { value[n]=0x10000000u | s; key[n++]=P31D_FLT_MAX; }
        value[n]=0x40+s; key[n++]=bits(10.0f*(float)s-20.0f+5.0f);
    }
    value[n]=0x10000010u; key[n++]=P31D_FLT_MAX;
    n_base=n;
}
static uint32_t at_value(const uint32_t *value, uint32_t v) {
    for (uint32_t i=0;i<n_base;++i) if (value[i]==v) return i;
    return 0;
}

int main(void) {
    uint32_t key[64], value[64];
    const char *name;
    P31dSortCounts c;

    name="clean list"; base(key,value);
    uint32_t copy[64]; memcpy(copy,key,4*n_base);
    c=run(name,key,value,n_base);
    CHECK(!memcmp(copy,key,4*n_base),"clean list changed");
    CHECK(c.nan+c.big_finite+c.big_inf+c.big_max+c.low+c.fill==0,"clean list counted");
    CHECK(c.pairs==6 && c.end_clear_larger==6 && c.unpaired==0,"census pairs %u end-larger %u unpaired %u",c.pairs,
          c.end_clear_larger,c.unpaired);

    name="NaN start"; base(key,value);
    uint32_t s=at_value(value,0x8042), e=at_value(value,0x42);
    key[s]=NAN_Q; c=run(name,key,value,n_base);
    CHECK(c.nan==1 && key[s]==p31d_below(key[e]),"start 0x%08x end 0x%08x",key[s],key[e]);

    name="NaN end"; base(key,value);
    key[e]=NAN_NEG; c=run(name,key,value,n_base);
    CHECK(c.nan==1 && key[e]==p31d_above(key[s]),"start 0x%08x end 0x%08x",key[s],key[e]);

    name="NaN end, partner start at 0"; base(key,value);
    key[s]=0; key[e]=NAN_Q; c=run(name,key,value,n_base);
    CHECK(key[e]==1,"end 0x%08x",key[e]);

    name="NaN start, partner end at -0"; base(key,value);
    key[e]=0x80000000u; key[s]=NAN_Q; c=run(name,key,value,n_base);
    CHECK(key[s]==0x80000001u,"start 0x%08x",key[s]);

    name="both NaN"; base(key,value);
    key[s]=NAN_Q; key[e]=NAN_Q; c=run(name,key,value,n_base);
    CHECK(c.nan==2 && key[s]==P31D_L && key[e]==P31D_LPLUS,"start 0x%08x end 0x%08x",key[s],key[e]);

    name="both NaN, end first"; base(key,value);
    { const uint32_t t=value[s]; value[s]=value[e]; value[e]=t; }
    key[s]=NAN_Q; key[e]=NAN_Q; c=run(name,key,value,n_base);
    CHECK(key[at_value(value,0x8042)]==P31D_L && key[at_value(value,0x42)]==P31D_LPLUS,"order");

    name="big start"; base(key,value);
    key[s]=BIG; c=run(name,key,value,n_base);
    CHECK(c.big_finite==1 && key[s]==P31D_L,"start 0x%08x",key[s]);

    name="big end"; base(key,value);
    key[e]=BIG; c=run(name,key,value,n_base);
    CHECK(c.big_finite==1 && key[e]==P31D_LPLUS,"end 0x%08x",key[e]);

    name="big at 1e19 exactly and just under"; base(key,value);
    key[e]=P31D_L; key[at_value(value,0x43)]=P31D_L-1; c=run(name,key,value,n_base);
    CHECK(c.big_finite==1 && key[e]==P31D_LPLUS && key[at_value(value,0x43)]==P31D_L-1,"limit");

    name="+infinity"; base(key,value);
    key[e]=P31D_INF; c=run(name,key,value,n_base);
    CHECK(c.big_inf==1 && key[e]==P31D_LPLUS,"end 0x%08x",key[e]);

    name="FLT_MAX with a real value"; base(key,value);
    key[s]=P31D_FLT_MAX; c=run(name,key,value,n_base);
    CHECK(c.big_max==1 && c.big_max_most==1 && key[s]==P31D_L,"start 0x%08x",key[s]);

    name="NaN start, partner big"; base(key,value);
    key[s]=NAN_Q; key[e]=BIG; c=run(name,key,value,n_base);
    CHECK(c.nan==1 && c.big_finite==1 && key[s]==P31D_L && key[e]==P31D_LPLUS,"start 0x%08x end 0x%08x",key[s],key[e]);

    name="NaN end, partner big (big first)"; base(key,value);
    key[s]=BIG; key[e]=NAN_Q; c=run(name,key,value,n_base);
    CHECK(key[s]==P31D_L && key[e]==P31D_LPLUS,"start 0x%08x end 0x%08x",key[s],key[e]);

    name="NaN on a fill entry"; base(key,value);
    const uint32_t f=at_value(value,0x10000001u);
    key[f]=NAN_Q; c=run(name,key,value,n_base);
    CHECK(c.fill==1 && c.nan==0 && key[f]==P31D_FLT_MAX,"fill 0x%08x",key[f]);

    name="big on a fill entry"; base(key,value);
    key[f]=BIG; c=run(name,key,value,n_base);
    CHECK(c.fill==1 && key[f]==P31D_FLT_MAX,"fill 0x%08x",key[f]);

    name="low key"; base(key,value);
    key[s]=LOW; c=run(name,key,value,n_base);
    CHECK(c.low==1 && key[s]==LOW,"start 0x%08x",key[s]);

    name="-infinity"; base(key,value);
    key[s]=0xff800000u; c=run(name,key,value,n_base);
    CHECK(c.low==1 && key[s]==0xff800000u,"start 0x%08x",key[s]);

    name="NaN start, partner end low"; base(key,value);
    key[e]=LOW; key[s]=NAN_Q; c=run(name,key,value,n_base);
    CHECK(c.low==1 && key[s]==p31d_below(LOW),"start 0x%08x",key[s]);

    name="NaN end, partner start -infinity"; base(key,value);
    key[s]=0xff800000u; key[e]=NAN_Q; c=run(name,key,value,n_base);
    CHECK(key[e]==0xff7fffffu,"end 0x%08x",key[e]);

    name="no partner, NaN start"; base(key,value);
    value[e]=0x77; key[s]=NAN_Q; c=run(name,key,value,n_base);
    CHECK(key[s]==P31D_L && c.unpaired==2,"start 0x%08x unpaired %u",key[s],c.unpaired);

    name="no partner, NaN end"; base(key,value);
    value[s]=0x8077; key[e]=NAN_Q; c=run(name,key,value,n_base);
    CHECK(key[e]==P31D_LPLUS,"end 0x%08x",key[e]);

    name="padding value left alone"; base(key,value);
    value[s]=P31D_PAD_VALUE; key[s]=P31D_1E20; c=run(name,key,value,n_base);
    CHECK(c.padding_values==1 && key[s]==P31D_1E20,"pad 0x%08x",key[s]);

    /* the second fill value (decision 25): 0x0fffffff with a FLT_MAX key, unpaired, among the real ones */
    name="clean list with 0x0fffffff fill"; base(key,value);
    value[n_base]=P31D_FILL_0FFF; key[n_base]=P31D_FLT_MAX;
    value[n_base+1]=value[2]; key[n_base+1]=key[2]; /* move entry 2 to the end, a 0x0fffffff in its place */
    value[2]=P31D_FILL_0FFF; key[2]=P31D_FLT_MAX; n_base+=2;
    memcpy(copy,key,4*n_base);
    c=run(name,key,value,n_base);
    CHECK(!memcmp(copy,key,4*n_base),"list with 0x0fffffff changed");
    CHECK(c.nan+c.big_finite+c.big_inf+c.big_max+c.low+c.fill==0,"counted %u %u %u %u %u %u",c.nan,c.big_finite,
          c.big_inf,c.big_max,c.low,c.fill);
    CHECK(c.fill_0fff==2 && c.fill_1000==4 && c.unpaired==0 && c.unpaired_max==0 && c.pairs==6,
          "fill 0fff %u 1000 %u unpaired %u (FLT_MAX %u) pairs %u",c.fill_0fff,c.fill_1000,c.unpaired,
          c.unpaired_max,c.pairs);
    const uint32_t g=2;

    name="NaN on a 0x0fffffff fill entry";
    key[g]=NAN_Q; c=run(name,key,value,n_base);
    CHECK(c.fill==1 && c.nan==0 && key[g]==P31D_FLT_MAX,"fill 0x%08x",key[g]);

    name="big on a 0x0fffffff fill entry";
    key[g]=BIG; c=run(name,key,value,n_base);
    CHECK(c.fill==1 && c.big_finite==0 && key[g]==P31D_FLT_MAX,"fill 0x%08x",key[g]);

    name="unpaired real with FLT_MAX"; base(key,value);
    value[e]=0x77u; key[e]=P31D_FLT_MAX; c=run(name,key,value,n_base);
    CHECK(c.big_max==1 && c.unpaired==2 && c.unpaired_max==1 && key[e]==P31D_LPLUS,
          "end 0x%08x unpaired %u (FLT_MAX %u)",key[e],c.unpaired,c.unpaired_max);

    name="everything at once"; base(key,value);
    key[at_value(value,0x8040)]=NAN_Q; key[at_value(value,0x41)]=BIG; key[at_value(value,0x8042)]=P31D_INF;
    key[at_value(value,0x43)]=P31D_FLT_MAX; key[at_value(value,0x10000003u)]=NAN_Q; key[at_value(value,0x8045)]=LOW;
    c=run(name,key,value,n_base);
    CHECK(c.nan==1 && c.big_finite==1 && c.big_inf==1 && c.big_max==1 && c.fill==1 && c.low==1,"counts");

    printf("p31d sort guard: %d failure(s)\n",failures);
    return failures!=0;
}
