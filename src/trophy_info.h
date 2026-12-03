/* The runtime's trophy list (runtime_services.c) for the overlay's Trophies tab (lbp3_overlay.cpp). */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int32_t id;
    char grade;           /* 'P', 'G', 'S', 'B', '?' (no trophy key) */
    int32_t hidden;       /* 1: name and description stay secret until unlocked */
    int32_t platinum_set; /* 1: counts towards the platinum (DLC trophies do not) */
    uint64_t unlocked;    /* unix time, 0 = locked */
    char name[128], description[1024];
    char icon[600];       /* PNG path, empty when there is none */
} RuntimeTrophy;

/* Number of trophies (loads the list on first use); title: the game's name, may be empty. */
int runtime_trophy_count(char *title, uint64_t title_size);
/* Copies trophy `index` (0-based); 0 when there is no such trophy. */
int runtime_trophy_get(int index, RuntimeTrophy *out);

#ifdef __cplusplus
}
#endif
