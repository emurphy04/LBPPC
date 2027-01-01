/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Painting (Popit > Stickers > Paint): saving the finished picture, and the colours of one that is opened again. */
#include "runtime.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AREA_W 1280
#define AREA_H 720
enum { G_HEIGHT = 0x463010, G_TEXTURE = 0x411410, G_LIST = 0x41d510 };
static unsigned char *img;
typedef uint32_t (ABI *HeightFn)(uint64_t);
typedef void (ABI *TextureFn)(uint32_t at, uint64_t texture, uint64_t c, uint64_t d, uint32_t e, uint32_t f, uint64_t g, uint64_t h);
typedef void (ABI *ListFn)(uint64_t list, uint32_t from, uint32_t to, uint32_t how, float size);
#define GAME(type, at) ((type)(void *)(img + (at)))

static int is_there(uint64_t texture) { return texture && (*(const uint8_t *)(uintptr_t)(texture + 0x45) & 0xfe) == 4; }
/* A painting's background has to be drawn with its colours as they are in the file. The game sees to that when one is
 * chosen (0x704484), but not when a painting is opened again: after a restart its cardboard came up far too dark, and was
 * saved like that. Here they are asked for as the background is drawn, with a copy of the picture's settings: the picture
 * itself, which may be seen elsewhere too, stays as it is. LBPPC_PAINT_GAMMA=0 turns it off. */
static int in_background;
static void texture_as_in_file(uint32_t at, uint64_t texture) {
    uint32_t how[10];
    if (!is_there(texture)) { GAME(TextureFn, G_TEXTURE)(at, texture, 0, 0, 0, 0, 0, 0); return; }
    memcpy(how, (const void *)(uintptr_t)(texture + 0x60), sizeof(how));
    how[2] &= ~0xf00u; /* 0x700 there: from sRGB */
    GAME(TextureFn, G_TEXTURE)(at, texture, (uint64_t)(uintptr_t)how, 0, 0, 0, 0, 0);
}
static ABI void picture_drawn(uint32_t at, uint64_t texture, uint64_t c, uint64_t d, uint32_t e, uint32_t f, uint64_t g, uint64_t h) {
    if (in_background && !c) texture_as_in_file(at, texture);
    else GAME(TextureFn, G_TEXTURE)(at, texture, c, d, e, f, g, h);
}
static ABI void background_drawn(uint64_t list, uint32_t from, uint32_t to, uint32_t how, float size) {
    in_background = 1;
    GAME(ListFn, G_LIST)(list, from, to, how, size);
    in_background = 0;
}

static uint32_t target_width(uint64_t target) { return *(const uint16_t *)(uintptr_t)(target + 8) >> (*(const uint32_t *)(uintptr_t)(target + 0x28) > 1); }
/* A finished painting is always 1280 x 720, but its memory was as big as the picture of the world: too small below that. */
static ABI uint32_t save_height(uint64_t target) {
    const uint32_t w = target_width(target), h = GAME(HeightFn, G_HEIGHT)(target);
    return w && w * h < AREA_W * AREA_H ? (AREA_W * AREA_H + w - 1) / w : h;
}

typedef struct Call { uint32_t site, target; const void *to; } Call;
static const Call save_call = {0x41dd06, G_HEIGHT, (const void *)save_height};
static const Call background_calls[] = {{0x41d802, G_LIST, (const void *)background_drawn}, {0x41bc9c, G_TEXTURE, (const void *)picture_drawn}};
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
    const char *off = getenv("LBPPC_PAINT_GAMMA");
    if (off && off[0] == '0') return;
    if (!page || !is_call(&background_calls[0]) || !is_call(&background_calls[1])) { fprintf(stderr, "Painting: unexpected game code, a background's colours are left as they are\n"); return; }
    for (int i = 0; i < 2; ++i) call_ours(&background_calls[i], page + 0x100 + 16 * i);
}
