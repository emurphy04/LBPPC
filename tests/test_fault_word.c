/* The fault report's text filter (src/fault_word.h): text is left out, pointers and floats are kept. */
#include "fault_word.h"
#include <stdio.h>
#include <string.h>
static int failures;
static void check(const char *bytes, int text) {
    uint64_t word;
    memcpy(&word,bytes,8);
    if (fault_word_is_text(word)!=text) { printf("FAIL %016llx: expected %d\n",(unsigned long long)word,text); ++failures; }
}
int main(void) {
    check("eyJhbGci",1);
    check("name\0\0\0",1);
    check("\0\0\0name",1);
    check("n\0a\0m\0e",1);
    check("\0\0\0\0\0\0\0",0);
    check("\x00\x1e\x82\x3e\x10\0\0",0); /* 0x103e821e00, a guest pointer */
    check("\x55\x82\xd4\xc4\x00\x00\x80\x3f",0); /* (-1700.07, 1.0), ticket #138 */
    puts(failures ? "fault-word-test: FAILED" : "fault-word-test: ok");
    return failures!=0;
}
