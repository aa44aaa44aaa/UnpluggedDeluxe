#include "custom/custom_loader.h"
#include "custom/custom_song.h"
#include "rbu/gem.h"
#include "rbu/bar.h"
#include "rbu/tempo.h"
#include "rbu/beat.h"
#include "rbu/measure.h"
#include "rbu/solo.h"
#include "common.h"
#include "log.h"

#include <stddef.h>
#include <string.h>
#include <pspsdk.h>
#include <pspuser.h>
#include <stdio.h>

static uint32_t load_version = 0;
static int custom_fid = -1;
static size_t custom_file_size = 0;
static int32_t g_diff0_file_offset = -1;
static int g_last_gems[4] = {0, 0, 0, 0};
static int g_last_bars[4] = {0, 0, 0, 0};
static int g_last_solos[4] = {0, 0, 0, 0};
static int g_last_fx_applied = 0;
static int g_last_fx_stripped = 0;
static float g_last_tempo_ms = 0.0f;
static int g_last_tempo_tick = 0;
static int g_last_tempo_us = 500000;
static int g_last_beat_tick = 0;
static float g_max_gem_ms = 0.0f;
static float g_max_bar_ms = 0.0f;
static uint32_t g_tmpl_base_pts = 0;
static uint32_t g_custom_base_pts = 0;

static uint32_t calc_track_base_pts(const GameGem *gems, uint32_t count) {
  if (!IS_VALID_USER_PTR((uint32_t)gems) || count == 0 || count > 32768U) {
    return 0;
  }
  uint32_t pts = 0;
  for (uint32_t i = 0; i < count; i++) {
    pts += 25U;
    uint16_t dur_ticks = (gems[i].mDurationTicks > 0U && gems[i].mDurationTicks != 0x7FFFU)
                             ? gems[i].mDurationTicks
                             : gems[i].mDurationMsWindow;
    if (dur_ticks >= 240U) {
      pts += (uint32_t)dur_ticks / 40U;
    }
  }
  return pts;
}

int start_custom_load(char const *custom_path) {
  if (!custom_path) {
    return -1;
  }
  if (custom_fid >= 0) {
    sceIoClose(custom_fid);
    custom_fid = -1;
  }

  custom_fid = sceIoOpen(custom_path, PSP_O_RDONLY, 0777);
  if (custom_fid < 0) {
    ud_log("start_custom_load: failed to open '%s' (0x%08X)",
           custom_path, (unsigned int)custom_fid);
    return custom_fid;
  }

  SceOff size = sceIoLseek(custom_fid, 0, SEEK_END);
  custom_file_size = (size > 0) ? (size_t)size : 0;
  sceIoLseek32(custom_fid, 0, SEEK_SET);

  // Get the custom's parser version
  if (sceIoRead(custom_fid, &load_version, sizeof(load_version)) != sizeof(load_version)) {
    ud_log("start_custom_load: failed reading version header");
    end_custom_load();
    return -1;
  }

  // Reset per-song duration accumulators
  g_diff0_file_offset = -1;
  g_last_fx_applied = 0;
  g_last_fx_stripped = 0;
  g_last_tempo_ms = 0.0f;
  g_last_tempo_tick = 0;
  g_last_tempo_us = 500000;
  g_last_beat_tick = 0;
  g_max_gem_ms = 0.0f;
  g_max_bar_ms = 0.0f;
  g_tmpl_base_pts = 0;
  g_custom_base_pts = 0;

  // Skip header
  sceIoLseek32(custom_fid, CUSTOM_LOAD_SIZE, SEEK_SET);
  return custom_fid;
}

size_t get_custom_file_size(void) {
  return custom_file_size;
}

static int replace_tempos(const GameProfile *p, int tempo_count, TempoInfoPoint *new_tempo_map) {
  if (!p || !IS_VALID_USER_PTR(p->tempo_map_ptr_addr) || !new_tempo_map || tempo_count <= 0) {
    return -1;
  }
  MultiTempoTempoMap *tempo_map = *(MultiTempoTempoMap **)(p->tempo_map_ptr_addr);
  if (!IS_VALID_USER_PTR(tempo_map)) {
    return -1;
  }
  tempo_map->points = new_tempo_map;
  tempo_map->capacity = (unsigned int)tempo_count;
  tempo_map->size = (unsigned int)tempo_count;
  return 0;
}

static int replace_beats(const GameProfile *p, int beat_count, BeatInfo *new_beat_map) {
  if (!p || !IS_VALID_USER_PTR(p->beat_map_ptr_addr) || !new_beat_map || beat_count <= 0) {
    return -1;
  }
  BeatMap *beat_map = *(BeatMap **)(p->beat_map_ptr_addr);
  if (!IS_VALID_USER_PTR(beat_map)) {
    return -1;
  }
  beat_map->beats = new_beat_map;
  beat_map->capacity = (unsigned int)beat_count;
  beat_map->size = (unsigned int)beat_count;
  return 0;
}

static int replace_measures(const GameProfile *p, int measure_count, TimeSigChange *new_measure_map) {
  if (!p || !IS_VALID_USER_PTR(p->measure_map_ptr_addr) || !new_measure_map || measure_count <= 0) {
    return -1;
  }
  MeasureMap *measure_map = *(MeasureMap **)(p->measure_map_ptr_addr);
  if (!IS_VALID_USER_PTR(measure_map)) {
    return -1;
  }
  measure_map->time_sigs = new_measure_map;
  measure_map->capacity = (unsigned int)measure_count;
  measure_map->size = (unsigned int)measure_count;
  return 0;
}

static int replace_gems(const GameProfile *p, GameGem *gems, uint32_t count, uint32_t track) {
  if (!p || !IS_VALID_USER_PTR(p->gem_root_ptr_addr)) {
    return -1;
  }
  uint32_t *root_ptr = (uint32_t *)(p->gem_root_ptr_addr);
  if (!IS_VALID_USER_PTR(*root_ptr)) {
    return -1;
  }
  uint32_t *track_watchers = (uint32_t *)(*root_ptr + 0x38);
  if (!IS_VALID_USER_PTR(track_watchers[track])) {
    return -1;
  }

  uint32_t *track_watcher = (uint32_t *)(track_watchers[track]);
  if (!IS_VALID_USER_PTR(*track_watcher)) {
    return -1;
  }
  uint32_t *game_gem_vec = (uint32_t *)(*track_watcher + 0x8);

  // When we are in the menu, this will be 2 (which is not what we want)
  if (*game_gem_vec == 2 || !IS_VALID_USER_PTR(*game_gem_vec)) {
    return 0;
  }

  GameGem **gem_data = (GameGem **)((void *)(*game_gem_vec + 0x8));
  uint32_t *gem_capacity = (uint32_t *)(*game_gem_vec + 0xC);
  uint32_t *gem_size = (uint32_t *)(*game_gem_vec + 0x10);

  // Accumulate template & custom base points BEFORE replacing the template gem vector
  g_tmpl_base_pts += calc_track_base_pts(*gem_data, *gem_size);
  g_custom_base_pts += calc_track_base_pts(gems, count);

  *gem_data = gems;
  *gem_capacity = count;
  *gem_size = count;
  return 0;
}

static int replace_gem_infos(BumpAllocator *allocator, const GameProfile *p,
                             uint32_t count, uint32_t track, uint32_t difficulty) {
  if (!allocator || !p || !IS_VALID_USER_PTR(p->track_root_ptr_addr)) {
    return -1;
  }
  uint32_t *root_ptr = (uint32_t *)(p->track_root_ptr_addr);
  if (!IS_VALID_USER_PTR(*root_ptr)) {
    return -1;
  }
  uint32_t *vec_ptr = (uint32_t *)(*root_ptr + 0x104);
  if (!IS_VALID_USER_PTR(*vec_ptr)) {
    return -1;
  }
  uint32_t *diff_vec = (uint32_t *)(*vec_ptr + 4 * difficulty);
  if (!IS_VALID_USER_PTR(*diff_vec)) {
    return -1;
  }

  uint32_t *unk = (uint32_t *)(*diff_vec);
  if (!IS_VALID_USER_PTR(*unk)) return -1;
  uint32_t *unk_2 = (uint32_t *)(*unk);
  if (!IS_VALID_USER_PTR(*unk_2)) return -1;
  uint32_t *unk_3 = (uint32_t *)(*unk_2);
  if (!IS_VALID_USER_PTR(*unk_3)) return -1;

  uint32_t *gem_info_list = (uint32_t *)(*unk_3 + 4 * track);
  if (!IS_VALID_USER_PTR(*gem_info_list)) {
    return -1;
  }

  // Always allocate a valid non-NULL buffer even when count == 0 (empty instrument track),
  // matching upstream bump_alloc behavior so the engine never dereferences NULL.
  size_t alloc_size = (count > 0) ? (size_t)count : 4U;
  char *new_gem_infos = (char *)bump_alloc(allocator, alloc_size, 4);
  if (!new_gem_infos) {
    ud_log("ERROR: bump_alloc failed for gem_infos (track=%u, count=%u)",
           (unsigned int)track, (unsigned int)count);
    return -1;
  }
  if (count == 0) {
    memset(new_gem_infos, 0, alloc_size);
  } else {
    for (uint32_t i = 0; i < count; ++i) {
      new_gem_infos[i] = (char)((0xF - (i % 0x10)) << 4);
    }
  }

  char **gem_data = (char **)((void *)(*gem_info_list + 0x4));
  uint32_t *gem_capacity = (uint32_t *)(*gem_info_list + 0x8);
  uint32_t *gem_size = (uint32_t *)(*gem_info_list + 0xC);

  *gem_capacity = count;
  *gem_size = count;
  *gem_data = new_gem_infos;
  return 0;
}

static int replace_bars(const GameProfile *p, BarInfo *bars, uint32_t count, uint32_t track) {
  if (!p || !IS_VALID_USER_PTR(p->track_root_ptr_addr)) {
    return -1;
  }
  uint32_t *root_ptr = (uint32_t *)(p->track_root_ptr_addr);
  if (!IS_VALID_USER_PTR(*root_ptr)) return -1;

  uint32_t *vec_ptr = (uint32_t *)(*root_ptr + 0x1E0);
  if (!IS_VALID_USER_PTR(*vec_ptr)) return -1;

  uint32_t *unk_ptr = (uint32_t *)(*vec_ptr + 4 * track);
  if (!IS_VALID_USER_PTR(*unk_ptr)) return -1;

  uint32_t *vtable = (uint32_t *)(*unk_ptr + 0xC);
  if (!IS_VALID_USER_PTR(*vtable)) return -1;

  uint32_t *song_data = (uint32_t *)(*vtable + 0xC);
  if (!IS_VALID_USER_PTR(*song_data)) return -1;

  BarInfo **bar_vec = (BarInfo **)((void *)(*song_data + 0xC));
  uint32_t *bp_capacity = (uint32_t *)(*song_data + 0x10);
  uint32_t *bp_size = (uint32_t *)(*song_data + 0x14);

  *bar_vec = bars;
  *bp_capacity = count;
  *bp_size = count;
  return 0;
}

static void replace_ui_solos(const GameProfile *p, SoloEvent *solos, uint32_t count, uint32_t track) {
  if (!p || !IS_VALID_USER_PTR(p->track_root_ptr_addr)) {
    return;
  }
  uint32_t *root_ptr = (uint32_t *)(p->track_root_ptr_addr);
  if (!IS_VALID_USER_PTR(*root_ptr)) {
    return;
  }

  const uint32_t ui_track_offset = 0x28 * track;

  // Clamp UI solo count to MAX_UI_SOLOS (4) to prevent overwriting solo_count at +0x338
  uint32_t ui_count = (count > MAX_UI_SOLOS) ? MAX_UI_SOLOS : count;
  if (!solos) {
    ui_count = 0;
  }

  uint32_t *solo_count = (uint32_t *)(*root_ptr + ui_track_offset + 0x338);
  *solo_count = ui_count;

  float *solo_start_ms = (float *)(*root_ptr + ui_track_offset + 0x33C);
  float *solo_end_ms = (float *)(*root_ptr + ui_track_offset + 0x328);

  for (uint32_t i = 0; i < ui_count; ++i) {
    float start_ms = solos[i].ms;
    float end_ms = start_ms + solos[i].ms_duration;
    solo_start_ms[i] = start_ms;
    solo_end_ms[i] = end_ms;
  }
}

static void replace_solos(const GameProfile *p, SoloEvent *solos, uint32_t count, uint32_t track) {
  if (!p || !IS_VALID_USER_PTR(p->track_root_ptr_addr)) {
    return;
  }
  uint32_t *root_ptr = (uint32_t *)(p->track_root_ptr_addr);
  if (!IS_VALID_USER_PTR(*root_ptr)) {
    return;
  }

  uint32_t *vec_ptr = (uint32_t *)(*root_ptr + 0x58 + track * 0xC);
  if (count == 0 || !solos) {
    solos = NULL;
    count = 0;
  }

  *(vec_ptr) = (uint32_t)solos;
  *(vec_ptr + 1) = count;
  *(vec_ptr + 2) = count;

  replace_ui_solos(p, solos, count, track);
}

static int read_map_section(BumpAllocator *allocator, void **map_ptr, size_t data_size) {
  size_t count = 0;
  *map_ptr = NULL;

  if (custom_fid < 0 || !allocator) {
    return -1;
  }

  if (sceIoRead(custom_fid, &count, sizeof(count)) != sizeof(count)) {
    return -1;
  }

  if (count > 32768) {
    ud_log("ERROR: Corrupt map section count=%u", (unsigned int)count);
    return -1;
  }

  if (count == 0) {
    return 0;
  }

  const size_t num_bytes = data_size * count;
  void *buf = bump_alloc(allocator, num_bytes, 4);
  if (!buf) {
    ud_log("ERROR: bump_alloc failed for map section (%u bytes)", (unsigned int)num_bytes);
    return -1;
  }

  if (sceIoRead(custom_fid, buf, num_bytes) != (int)num_bytes) {
    return -1;
  }

  *map_ptr = buf;
  return (int)count;
}

int load_tempo_map(BumpAllocator *allocator, const GameProfile *profile) {
  TempoInfoPoint *new_tempo_map = NULL;
  int tempo_count = read_map_section(allocator, (void **)&new_tempo_map, sizeof(TempoInfoPoint));
  if (tempo_count <= 0) return -1;
  g_last_tempo_ms = new_tempo_map[tempo_count - 1].ms;
  g_last_tempo_tick = new_tempo_map[tempo_count - 1].tick;
  g_last_tempo_us = new_tempo_map[tempo_count - 1].tempo;
  return replace_tempos(profile, tempo_count, new_tempo_map);
}

int load_beat_map(BumpAllocator *allocator, const GameProfile *profile) {
  BeatInfo *new_beat_map = NULL;
  int beat_count = read_map_section(allocator, (void **)&new_beat_map, sizeof(BeatInfo));
  if (beat_count <= 0) return -1;
  g_last_beat_tick = new_beat_map[beat_count - 1].tick;
  return replace_beats(profile, beat_count, new_beat_map);
}

int load_measure_map(BumpAllocator *allocator, const GameProfile *profile) {
  TimeSigChange *new_measure_map = NULL;
  int measure_count = read_map_section(allocator, (void **)&new_measure_map, sizeof(TimeSigChange));
  if (measure_count <= 0) return -1;
  return replace_measures(profile, measure_count, new_measure_map);
}

int set_load_difficulty(uint32_t difficulty) {
  if (custom_fid < 0 || difficulty > 3) {
    return -1;
  }

  // Record exact file offset of difficulty 0 so trailing RBFX block can be read cleanly
  g_diff0_file_offset = (int32_t)sceIoLseek32(custom_fid, 0, SEEK_CUR);

  uint32_t curr_diff = 0;
  while (curr_diff < difficulty) {
    int section_size = 0;
    if (sceIoRead(custom_fid, &section_size, sizeof(int)) != sizeof(int) || section_size < 0) {
      return -1;
    }
    sceIoLseek32(custom_fid, section_size, SEEK_CUR);
    ++curr_diff;
  }

  sceIoLseek32(custom_fid, 4, SEEK_CUR);
  return 0;
}

int load_gems(BumpAllocator *allocator, const GameProfile *profile, uint32_t difficulty) {
  if (custom_fid < 0 || !allocator || !profile) {
    return -1;
  }

  for (int i = 0; i < 4; i++) {
    int num_gems = 0;
    if (sceIoRead(custom_fid, &num_gems, sizeof(int)) != sizeof(int) || num_gems < 0 || num_gems > 32768) {
      ud_log("ERROR: Invalid num_gems=%d on track %d", num_gems, i);
      return -1;
    }
    g_last_gems[i] = num_gems;

    GameGem *gem_alloc = NULL;
    if (num_gems > 0) {
      const size_t gem_size = sizeof(GameGem) * (size_t)num_gems;
      gem_alloc = (GameGem *)bump_alloc(allocator, gem_size, 4);
      if (!gem_alloc) {
        ud_log("ERROR: bump_alloc failed for gems (%u bytes, track=%d)", (unsigned int)gem_size, i);
        return -1;
      }
      if (sceIoRead(custom_fid, gem_alloc, gem_size) != (int)gem_size) {
        return -1;
      }
      for (int g = 0; g < num_gems; g++) {
        float end_ms = gem_alloc[g].mMs + (float)gem_alloc[g].mDurationMs;
        if (end_ms > g_max_gem_ms) {
          g_max_gem_ms = end_ms;
        }
      }
    } else {
      // Keep a valid zeroed dummy block so empty tracks (e.g. instrumentals) never get NULL
      gem_alloc = (GameGem *)bump_alloc(allocator, sizeof(GameGem), 4);
      if (gem_alloc) {
        memset(gem_alloc, 0, sizeof(GameGem));
      }
    }

    replace_gems(profile, gem_alloc, (uint32_t)num_gems, (uint32_t)i);
    if (replace_gem_infos(allocator, profile, (uint32_t)num_gems, (uint32_t)i, difficulty) < 0) {
      return -1;
    }
  }
  return 0;
}

int load_bars(BumpAllocator *allocator, const GameProfile *profile) {
  if (custom_fid < 0 || !allocator || !profile) {
    return -1;
  }

  for (int i = 0; i < 4; i++) {
    int num_bars = 0;
    if (sceIoRead(custom_fid, &num_bars, sizeof(int)) != sizeof(int) || num_bars < 0 || num_bars > 16384) {
      ud_log("ERROR: Invalid num_bars=%d on track %d", num_bars, i);
      return -1;
    }
    g_last_bars[i] = num_bars;

    BarInfo *bar_alloc = NULL;
    if (num_bars > 0) {
      const size_t bar_size = sizeof(BarInfo) * (size_t)num_bars;
      bar_alloc = (BarInfo *)bump_alloc(allocator, bar_size, 4);
      if (!bar_alloc) {
        ud_log("ERROR: bump_alloc failed for bars (%u bytes, track=%d)", (unsigned int)bar_size, i);
        return -1;
      }
      if (sceIoRead(custom_fid, bar_alloc, bar_size) != (int)bar_size) {
        return -1;
      }
      for (int b = 0; b < num_bars; b++) {
        if (bar_alloc[b].end_ms > g_max_bar_ms) {
          g_max_bar_ms = bar_alloc[b].end_ms;
        }
      }
    } else {
      bar_alloc = (BarInfo *)bump_alloc(allocator, sizeof(BarInfo), 4);
      if (bar_alloc) {
        memset(bar_alloc, 0, sizeof(BarInfo));
      }
    }

    replace_bars(profile, bar_alloc, (uint32_t)num_bars, (uint32_t)i);
  }
  return 0;
}

int load_solos(BumpAllocator *allocator, const GameProfile *profile) {
  if (custom_fid < 0 || !allocator || !profile) {
    return -1;
  }

  for (int i = 0; i < 4; i++) {
    g_last_solos[i] = 0;
    if (load_version >= 2) {
      int num_solos = 0;
      if (sceIoRead(custom_fid, &num_solos, sizeof(int)) != sizeof(int) || num_solos < 0 || num_solos > 256) {
        replace_solos(profile, NULL, 0, (uint32_t)i);
        continue;
      }
      g_last_solos[i] = num_solos;

      if (num_solos == 0) {
        replace_solos(profile, NULL, 0, (uint32_t)i);
      } else {
        const size_t solo_size = sizeof(SoloEvent) * (size_t)num_solos;
        SoloEvent *solo_alloc = (SoloEvent *)bump_alloc(allocator, solo_size, 4);
        if (!solo_alloc) {
          ud_log("Warning: bump_alloc failed for solos (track=%d), disabling solos", i);
          replace_solos(profile, NULL, 0, (uint32_t)i);
          sceIoLseek32(custom_fid, (int)solo_size, SEEK_CUR);
          continue;
        }
        if (sceIoRead(custom_fid, solo_alloc, solo_size) == (int)solo_size) {
          replace_solos(profile, solo_alloc, (uint32_t)num_solos, (uint32_t)i);
        } else {
          replace_solos(profile, NULL, 0, (uint32_t)i);
        }
      }
    } else {
      replace_solos(profile, NULL, 0, (uint32_t)i);
    }
  }
  return 0;
}

void clear_all_solos(const GameProfile *profile) {
  if (!profile) {
    return;
  }
  for (int i = 0; i < 4; i++) {
    g_last_solos[i] = 0;
    replace_solos(profile, NULL, 0, (uint32_t)i);
  }
}

/*
 * Optional trailing RBFX screen-effects block (appended after difficulty 3 in .RBU):
 *   u32 magic = 0x58464252 ("RBFX")
 *   u32 flags (bit 0 = clear template screen effects)
 *   u32 count (number of RbfxRange entries)
 *   RbfxRange[count] = { int32 start_tick, int32 end_tick, int32 fx_id (38..52) }
 *
 * Patches the loaded BEATMATCH script VM event list directly in RAM (0x096E5280)
 * in-place with zero extra heap allocation. Preserves gameplay triggers (32, 33, 35)
 * and only touches screen-effect VM scripts (36..52).
 */
#define RBFX_MAGIC_LE       0x58464252U
#define RBFX_FX_OFF         36
#define RBFX_MAX_RANGES     128
#define RBFX_MAX_EVENTS     256
#define RBFX_MAX_SCRIPTS    512
#define RBFX_MAX_SPECIAL    16
#define BEATMATCH_RAM_BASE  0x096E5280U
#define BEATMATCH_LIST_OFF  0x4AB0U

typedef struct {
  int32_t start_tick;
  int32_t end_tick;
  int32_t fx_id;
} RbfxRange;

typedef struct {
  int32_t tick;
  uint16_t fx_val;
  uint16_t slot_id;
} RbfxEvent;

static int parse_vm_script_fx(uint32_t sc_ptr, uint16_t *out_size, uint8_t *out_has_fx) {
  *out_size = 0;
  *out_has_fx = 0;
  if (!IS_VALID_USER_PTR(sc_ptr)) {
    return 0;
  }
  const uint8_t *b = (const uint8_t *)sc_ptr;
  uint32_t off = 0;
  for (int step = 0; step < 300; step++) {
    uint8_t op = b[off];
    if (op == 0xFFU) {
      *out_size = (uint16_t)(off + 4U);
      return 1;
    }
    if (op == 0x01U) {
      off += 4U;
    } else if (op == 0x16U && b[off + 1U] == 0x01U) {
      uint16_t fn_id = (uint16_t)b[off + 2U] | ((uint16_t)b[off + 3U] << 8);
      if (fn_id >= 36U && fn_id <= 52U) {
        *out_has_fx = 1;
      }
      off += 4U;
    } else if (op == 0x16U && (b[off + 1U] == 0x02U || b[off + 1U] == 0x03U)) {
      off += 8U;
    } else {
      return 0;
    }
  }
  return 0;
}

int load_screen_effects(const GameProfile *profile) {
  (void)profile;
  g_last_fx_applied = 0;
  g_last_fx_stripped = 0;

  if (custom_fid < 0 || g_diff0_file_offset < 0) {
    return 0;
  }

  // Seek past all 4 difficulty sections to locate optional trailing RBFX block
  sceIoLseek32(custom_fid, g_diff0_file_offset, SEEK_SET);
  for (int d = 0; d < 4; d++) {
    int sec_sz = 0;
    if (sceIoRead(custom_fid, &sec_sz, sizeof(int)) != sizeof(int) || sec_sz < 0) {
      return 0;
    }
    sceIoLseek32(custom_fid, sec_sz, SEEK_CUR);
  }

  uint32_t hdr[3] = {0, 0, 0};
  if (sceIoRead(custom_fid, hdr, sizeof(hdr)) != (int)sizeof(hdr)) {
    return 0; // Legacy .RBU without RBFX trailer
  }
  if (hdr[0] != RBFX_MAGIC_LE) {
    return 0;
  }

  const int clear_tmpl = (hdr[1] & 1U) ? 1 : 0;
  uint32_t range_cnt = hdr[2];
  if (range_cnt > RBFX_MAX_RANGES) {
    range_cnt = RBFX_MAX_RANGES;
  }

  static RbfxRange ranges[RBFX_MAX_RANGES];
  if (range_cnt > 0U) {
    size_t rb = (size_t)range_cnt * sizeof(RbfxRange);
    if (sceIoRead(custom_fid, ranges, rb) != (int)rb) {
      return -1;
    }
  }

  if (!clear_tmpl && range_cnt == 0U) {
    return 0;
  }

  // Validate BEATMATCH event list and generic list pointers in RAM
  const uint32_t list_ptr = *(volatile uint32_t *)(BEATMATCH_RAM_BASE + BEATMATCH_LIST_OFF);
  const uint32_t list_cap = *(volatile uint32_t *)(BEATMATCH_RAM_BASE + BEATMATCH_LIST_OFF + 4U);
  const uint32_t gen_ptr  = *(volatile uint32_t *)(BEATMATCH_RAM_BASE + BEATMATCH_LIST_OFF + 16U);
  const uint32_t gen_cap  = *(volatile uint32_t *)(BEATMATCH_RAM_BASE + BEATMATCH_LIST_OFF + 20U);

  if (!IS_VALID_USER_PTR(list_ptr) || list_ptr < BEATMATCH_RAM_BASE ||
      list_cap < 16U || list_cap > 4096U ||
      !IS_VALID_USER_PTR(gen_ptr) || gen_ptr < BEATMATCH_RAM_BASE || gen_cap != 45U) {
    ud_log("RBFX: BEATMATCH event table not recognized (list=0x%08X cap=%u gen=0x%08X gcap=%u)",
           (unsigned int)list_ptr, (unsigned int)list_cap,
           (unsigned int)gen_ptr, (unsigned int)gen_cap);
    return 0;
  }

  // Locate script pointer table header {n_scripts, arr_ptr} right after generic list
  uint32_t n_scripts = 0;
  uint32_t arr_ptr = 0;
  const uint32_t scan_lo = gen_ptr + 45U * 80U;
  const uint32_t scan_hi = scan_lo + 0x1000U;
  for (uint32_t h = scan_lo; h < scan_hi; h += 4U) {
    uint32_t cand_n = *(volatile uint32_t *)h;
    uint32_t cand_arr = *(volatile uint32_t *)(h + 4U);
    if (cand_n > 50U && cand_n < 4000U && cand_arr > h && (cand_arr - h) <= 0x40U &&
        IS_VALID_USER_PTR(cand_arr)) {
      n_scripts = cand_n;
      arr_ptr = cand_arr;
      break;
    }
  }
  if (n_scripts == 0U || arr_ptr == 0U) {
    ud_log("RBFX: Script pointer table not found after 0x%08X", (unsigned int)scan_lo);
    return 0;
  }
  if (n_scripts > RBFX_MAX_SCRIPTS) {
    n_scripts = RBFX_MAX_SCRIPTS;
  }

  static uint16_t sc_size[RBFX_MAX_SCRIPTS];
  static uint8_t sc_is_fx[RBFX_MAX_SCRIPTS];
  static uint8_t sc_used[RBFX_MAX_SCRIPTS];
  memset(sc_used, 0, n_scripts);

  volatile uint32_t *arr = (volatile uint32_t *)arr_ptr;
  for (uint32_t i = 0; i < n_scripts; i++) {
    parse_vm_script_fx(arr[i], &sc_size[i], &sc_is_fx[i]);
  }

  // Mark script IDs referenced by generic 45-entry list as used
  for (uint32_t k = 0; k < 45U; k++) {
    uint32_t w1 = *(volatile uint32_t *)(gen_ptr + k * 80U + 4U);
    uint32_t sid = w1 & 0x3FFFFU;
    if (sid < n_scripts) {
      sc_used[sid] = 1;
    }
  }

  // Pass 1: compact kept normal records in-place, save special records & empty/template samples
  static uint8_t empty_rec[80];
  static uint8_t tmpl_rec[80];
  static uint8_t specials[RBFX_MAX_SPECIAL][80];
  int have_empty = 0;
  int have_tmpl = 0;
  uint32_t bank_mask = 0;
  uint32_t n_kept = 0;
  uint32_t n_special = 0;
  uint32_t n_stripped = 0;

  uint8_t *list_bytes = (uint8_t *)list_ptr;
  for (uint32_t k = 0; k < list_cap; k++) {
    uint8_t *rec = list_bytes + k * 80U;
    uint32_t w0 = *(uint32_t *)(rec + 0);
    if (w0 != 1U) {
      if (!have_empty) {
        memcpy(empty_rec, rec, 80);
        have_empty = 1;
      }
      continue;
    }

    uint32_t w1 = *(uint32_t *)(rec + 4);
    uint32_t state = *(uint32_t *)(rec + 28);
    uint32_t sid = w1 & 0x3FFFFU;

    if (state != 5U) {
      if (sid < n_scripts) sc_used[sid] = 1;
      if (n_special < RBFX_MAX_SPECIAL) {
        memcpy(specials[n_special], rec, 80);
        n_special++;
      }
      continue;
    }

    if (!have_tmpl) {
      memcpy(tmpl_rec, rec, 80);
      bank_mask = w1 & 0xFFFC0000U;
      have_tmpl = 1;
    }

    if (clear_tmpl && sid < n_scripts && sc_is_fx[sid]) {
      n_stripped++;
      continue;
    }

    if (sid < n_scripts) sc_used[sid] = 1;
    if (n_kept != k) {
      memcpy(list_bytes + n_kept * 80U, rec, 80);
    }
    n_kept++;
  }

  if (!have_empty || !have_tmpl) {
    return 0;
  }

  // Build sorted transition events (ON at start_tick, OFF=36 at end_tick)
  static RbfxEvent evs[RBFX_MAX_EVENTS];
  uint32_t n_raw = 0;
  for (uint32_t i = 0; i < range_cnt && n_raw + 2U <= RBFX_MAX_EVENTS; i++) {
    int32_t t0 = ranges[i].start_tick;
    int32_t t1 = ranges[i].end_tick;
    int32_t fid = ranges[i].fx_id;
    if (fid < 38 || fid > 52 || t1 <= t0 || t0 < 0) continue;
    evs[n_raw].tick = t0;
    evs[n_raw].fx_val = (uint16_t)fid;
    evs[n_raw].slot_id = 0;
    n_raw++;
    evs[n_raw].tick = t1;
    evs[n_raw].fx_val = RBFX_FX_OFF;
    evs[n_raw].slot_id = 0;
    n_raw++;
  }

  // Insertion sort by (tick asc, OFF before ON at equal tick)
  for (uint32_t i = 1; i < n_raw; i++) {
    RbfxEvent key = evs[i];
    int j = (int)i - 1;
    while (j >= 0 && (evs[j].tick > key.tick ||
           (evs[j].tick == key.tick && evs[j].fx_val != RBFX_FX_OFF && key.fx_val == RBFX_FX_OFF))) {
      evs[j + 1] = evs[j];
      j--;
    }
    evs[j + 1] = key;
  }

  // Clean redundant OFF right where another FX starts at the exact same tick, & dupes
  uint32_t n_clean = 0;
  for (uint32_t i = 0; i < n_raw; i++) {
    if (n_clean > 0 && evs[n_clean - 1].tick == evs[i].tick &&
        evs[n_clean - 1].fx_val == RBFX_FX_OFF && evs[i].fx_val != RBFX_FX_OFF) {
      n_clean--;
    }
    if (n_clean > 0 && evs[n_clean - 1].tick == evs[i].tick &&
        evs[n_clean - 1].fx_val == evs[i].fx_val) {
      continue;
    }
    evs[n_clean++] = evs[i];
  }

  // Collect free VM script slots (>= 12 bytes) and map each distinct fx_val -> slot
  uint16_t free_slots[32];
  uint32_t n_free = 0;
  for (uint32_t i = 0; i < n_scripts && n_free < 32U; i++) {
    if (!sc_used[i] && sc_size[i] >= 12U) {
      free_slots[n_free++] = (uint16_t)i;
    }
  }

  uint16_t val_to_slot[64];
  memset(val_to_slot, 0xFF, sizeof(val_to_slot));
  uint32_t used_free = 0;

  // Always reserve first free slot for OFF (36) if any FX events exist
  if (n_clean > 0 && used_free < n_free) {
    uint16_t slot = free_slots[used_free++];
    val_to_slot[RBFX_FX_OFF] = slot;
    volatile uint32_t *sc = (volatile uint32_t *)arr[slot];
    sc[0] = 0x00310101U;
    sc[1] = 0x00000116U | ((uint32_t)RBFX_FX_OFF << 16);
    sc[2] = 0x000000FFU;
  }

  uint32_t n_fx = 0;
  for (uint32_t i = 0; i < n_clean; i++) {
    uint16_t v = evs[i].fx_val;
    if (v >= 64U) continue;
    if (val_to_slot[v] == 0xFFFFU) {
      if (used_free >= n_free) {
        continue; // No more free VM script slots for additional distinct FX types
      }
      uint16_t slot = free_slots[used_free++];
      val_to_slot[v] = slot;
      volatile uint32_t *sc = (volatile uint32_t *)arr[slot];
      sc[0] = 0x00310101U;
      sc[1] = 0x00000116U | ((uint32_t)v << 16);
      sc[2] = 0x000000FFU;
    }
    evs[n_fx] = evs[i];
    evs[n_fx].slot_id = val_to_slot[v];
    n_fx++;
  }

  // Clamp total records to list_cap
  if (n_kept + n_special >= list_cap) {
    n_fx = 0;
  } else if (n_kept + n_fx + n_special > list_cap) {
    n_fx = list_cap - n_kept - n_special;
  }

  // Backwards in-place merge of kept normal records [0..n_kept-1] and evs[0..n_fx-1]
  int ki = (int)n_kept - 1;
  int fi = (int)n_fx - 1;
  int dst = (int)(n_kept + n_fx) - 1;
  while (dst >= 0) {
    int take_fx = 0;
    if (ki < 0) {
      take_fx = 1;
    } else if (fi >= 0) {
      float k_tick = *(float *)(list_bytes + (uint32_t)ki * 80U + 16U);
      float f_tick = (float)evs[fi].tick;
      if (f_tick >= k_tick) {
        take_fx = 1;
      }
    }

    uint8_t *out_rec = list_bytes + (uint32_t)dst * 80U;
    if (take_fx) {
      memcpy(out_rec, tmpl_rec, 80);
      *(uint32_t *)(out_rec + 4) = bank_mask | (uint32_t)evs[fi].slot_id;
      float ft = (float)evs[fi].tick;
      *(float *)(out_rec + 16) = ft;
      *(float *)(out_rec + 20) = ft;
      *(uint32_t *)(out_rec + 28) = 5U;
      fi--;
    } else {
      if (dst != ki) {
        memcpy(out_rec, list_bytes + (uint32_t)ki * 80U, 80);
      }
      ki--;
    }
    dst--;
  }

  // Append preserved special records and fill remaining capacity with empty_rec
  uint32_t total = n_kept + n_fx;
  for (uint32_t s = 0; s < n_special && total < list_cap; s++) {
    memcpy(list_bytes + total * 80U, specials[s], 80);
    total++;
  }
  for (uint32_t k = total; k < list_cap; k++) {
    memcpy(list_bytes + k * 80U, empty_rec, 80);
  }

  sceKernelDcacheWritebackAll();

  g_last_fx_stripped = (int)n_stripped;
  g_last_fx_applied = (int)n_fx;
  ud_log("  Patched BEATMATCH FX in RAM: stripped=%u injected=%u (distinct=%u/%u slots)",
         (unsigned int)n_stripped, (unsigned int)n_fx,
         (unsigned int)used_free, (unsigned int)n_free);
  return 0;
}

float apply_custom_song_duration(const GameProfile *profile) {
  float beat_end_ms = g_last_tempo_ms;
  if (g_last_beat_tick > g_last_tempo_tick && g_last_tempo_us > 0) {
    beat_end_ms = g_last_tempo_ms +
                  (float)(g_last_beat_tick - g_last_tempo_tick) *
                  ((float)g_last_tempo_us / 480000.0f);
  }

  float end_ms = beat_end_ms;
  if (g_max_bar_ms > end_ms) end_ms = g_max_bar_ms;
  if (g_max_gem_ms > end_ms) end_ms = g_max_gem_ms;

  // Add 2.5s outro margin after the final beat/note so the song ends naturally
  end_ms += 2500.0f;

  if (profile && profile->song_end_ms_offset != 0 &&
      IS_VALID_USER_PTR(profile->track_root_ptr_addr) &&
      end_ms >= 15000.0f && end_ms <= 3600000.0f) {
    uint32_t track_root = *(volatile uint32_t *)(profile->track_root_ptr_addr);
    if (IS_VALID_USER_PTR(track_root)) {
      float old_ms = *(volatile float *)(track_root + profile->song_end_ms_offset);
      *(volatile float *)(track_root + profile->song_end_ms_offset) = end_ms;
      ud_log("  Patched song_end_ms @ track_root+0x%X: %d -> %d ms",
             (unsigned int)profile->song_end_ms_offset, (int)old_ms, (int)end_ms);
    }
  }
  return end_ms;
}

void apply_custom_star_thresholds(const GameProfile *profile) {
  if (!profile || profile->star_thresholds_offset == 0 ||
      !IS_VALID_USER_PTR(profile->track_root_ptr_addr) ||
      g_tmpl_base_pts < 500U || g_custom_base_pts < 250U) {
    return;
  }

  uint32_t track_root = *(volatile uint32_t *)(profile->track_root_ptr_addr);
  if (!IS_VALID_USER_PTR(track_root)) {
    return;
  }

  volatile int32_t *stars = (volatile int32_t *)(track_root + profile->star_thresholds_offset);
  int32_t orig_s1 = stars[0];
  int32_t orig_s4 = stars[3];
  int32_t orig_s5 = stars[4];
  int32_t orig_sg = stars[5];

  // Sanity check that the memory holds a valid strictly-increasing star table
  if (orig_s1 < 500 || orig_s5 <= orig_s4 || orig_s4 <= orig_s1) {
    return;
  }

  float scale = (float)g_custom_base_pts / (float)g_tmpl_base_pts;
  if (scale < 0.08f) scale = 0.08f;
  if (scale > 4.0f)  scale = 4.0f;

  int32_t new_s1 = (int32_t)((float)orig_s1 * scale);
  if (new_s1 < 500) new_s1 = 500;
  int32_t new_s2 = new_s1 * 2;
  int32_t new_s3 = new_s1 * 3;
  int32_t new_s4 = (int32_t)((float)orig_s4 * scale);
  int32_t new_s5 = (int32_t)((float)orig_s5 * scale);
  int32_t new_sg = (orig_sg > orig_s5) ? (int32_t)((float)orig_sg * scale) : 0;

  if (new_s4 <= new_s3) new_s4 = new_s3 + new_s1;
  if (new_s5 <= new_s4) new_s5 = new_s4 + (new_s4 - new_s3);
  if (orig_sg > orig_s5 && new_sg <= new_s5) new_sg = new_s5 + (new_s5 / 10);

  stars[0] = new_s1;
  stars[1] = new_s2;
  stars[2] = new_s3;
  stars[3] = new_s4;
  stars[4] = new_s5;
  if (orig_sg > orig_s5) {
    stars[5] = new_sg;
  }
  if (profile->star_3_mirror_offset != 0) {
    *(volatile int32_t *)(track_root + profile->star_3_mirror_offset) = new_s3;
  }

  ud_log("  Patched star thresholds (base_pts %u -> %u, scale=%d%%): 1*=%d 3*=%d 4*=%d 5*=%d (was %d)",
         (unsigned int)g_tmpl_base_pts, (unsigned int)g_custom_base_pts,
         (int)(scale * 100.0f),
         (int)new_s1, (int)new_s3, (int)new_s4, (int)new_s5, (int)orig_s5);
}

void log_last_chart_stats(void) {
  ud_log("  Chart stats: v%u gems=[%d,%d,%d,%d] bars=[%d,%d,%d,%d] solos=[%d,%d,%d,%d] fx=[-%d/+%d]",
         (unsigned int)load_version,
         g_last_gems[0], g_last_gems[1], g_last_gems[2], g_last_gems[3],
         g_last_bars[0], g_last_bars[1], g_last_bars[2], g_last_bars[3],
         g_last_solos[0], g_last_solos[1], g_last_solos[2], g_last_solos[3],
         g_last_fx_stripped, g_last_fx_applied);
}

int end_custom_load(void) {
  if (custom_fid >= 0) {
    sceIoClose(custom_fid);
    custom_fid = -1;
  }
  custom_file_size = 0;
  return 0;
}
