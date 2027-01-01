/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Painting (Popit > Stickers > Paint): saving the finished picture. */
#include "runtime.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define AREA_W 1280
#define AREA_H 720
enum { G_HEIGHT = 0x463010 };
static unsigned char *img;
typedef uint32_t (ABI *HeightFn)(uint64_t);
#define GAME(type, at) ((type)(void *)(img + (at)))

static uint32_t target_width(uint64_t target) { return *(const uint16_t *)(uintptr_t)(target + 8) >> (*(const uint32_t *)(uintptr_t)(target + 0x28) > 1); }
/* A finished painting is always 1280 x 720, but its memory was as big as the picture of the world: too small below that. */
static ABI uint32_t save_height(uint64_t target) {
    const uint32_t w = target_width(target), h = GAME(HeightFn, G_HEIGHT)(target);
    return w && w * h < AREA_W * AREA_H ? (AREA_W * AREA_H + w - 1) / w : h;
}

typedef struct Call { uint32_t site, target; const void *to; } Call;
static const Call save_call = {0x41dd06, G_HEIGHT, (const void *)save_height};
static int is_call(const Call *c) {
    int32_t d;
    memcpy(&d, img + c->site + 1, 4);
    return img[c->site] == 0xe8 && c->site + 5 + (int64_t)d == c->target;
}
static void call_ours(const Call *c, unsigned char *stub) {
    memcpy(stub, "\xff\x25\x00\x00\x00\x00", 6); /* jmp [what follows] */
    memcpy(stub + 6, &c->to, 8);
    const int32_t d = (int32_t)((intptr_t)stub - (intptr_t)(img + c->site + 5));
    memcpy(img + c->site + 1, &d, 4);
}
/* Before the game starts, with a page of memory for code within reach of the game's (probe.c). */
void lbp3_paint_save_install(unsigned char *image, unsigned char *page) {
    img = image;
    if (!page || !is_call(&save_call)) fprintf(stderr, "Painting: unexpected game code, saving is left as it is\n");
    else call_ours(&save_call, page + 0x10);
}
