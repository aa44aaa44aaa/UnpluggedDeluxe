#ifndef CUSTOM_LOADER_H
#define CUSTOM_LOADER_H

#include <stdint.h>
#include <stddef.h>
#include "allocation/bump_alloc.h"
#include "rbu/game_profile.h"

int start_custom_load(char const *custom_path);
size_t get_custom_file_size(void);
int end_custom_load(void);

int load_tempo_map(BumpAllocator *allocator, const GameProfile *profile);
int load_beat_map(BumpAllocator *allocator, const GameProfile *profile);
int load_measure_map(BumpAllocator *allocator, const GameProfile *profile);

int set_load_difficulty(uint32_t difficulty);

int load_gems(BumpAllocator *allocator, const GameProfile *profile, uint32_t difficulty);
int load_bars(BumpAllocator *allocator, const GameProfile *profile);
int load_solos(BumpAllocator *allocator, const GameProfile *profile);
int load_screen_effects(const GameProfile *profile);
void clear_all_solos(const GameProfile *profile);
float apply_custom_song_duration(const GameProfile *profile);
void apply_custom_star_thresholds(const GameProfile *profile);
void log_last_chart_stats(void);

#endif
