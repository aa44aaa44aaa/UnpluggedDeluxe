#ifndef GAME_PROFILE_H
#define GAME_PROFILE_H

#include <stdint.h>
#include "config.h"

typedef enum {
  GAME_REGION_UNKNOWN = 0,
  GAME_REGION_US,      // ULUS10418
  GAME_REGION_EU,      // ULES01243
  GAME_REGION_EU_ALT,  // ULES01242
  GAME_REGION_US_LITE  // ULUS10467
} GameRegion;

typedef struct {
  const char *game_id;
  const char *name;
  GameRegion region;
  int verified; // 1 = known verified offsets, 0 = needs pattern scan or INI override

  // Code patch / hook addresses
  uint32_t jal_open_async;
  uint32_t j_init_game;
  uint32_t file_size_check_addr;
  uint32_t file_size_patch_instr;
  uint32_t hash_check_addr;
  uint32_t verify_files_func;
  uint32_t jal_verify_files;

  // Game data & state addresses
  uint32_t difficulty_ptr_addr;
  uint32_t tempo_map_ptr_addr;
  uint32_t measure_map_ptr_addr;
  uint32_t beat_map_ptr_addr;
  uint32_t gem_root_ptr_addr;
  uint32_t track_root_ptr_addr;

  uint32_t initial_track1_addr;
  uint32_t initial_track2_addr;
  uint32_t current_track_addr;

  uint32_t song_count1_addr;
  uint32_t song_count2_addr;
  uint32_t song_info_last_addr;

  uint32_t dict_addr;
  uint32_t dict_count_addr;
  uint32_t diff_offset;
  uint32_t era_offset;
  uint32_t genre_offset;

  // End-of-song watcher, duration & star threshold addresses
  uint32_t game_obj_ptr_addr;
  uint32_t song_active_flag_addr;
  uint32_t force_end_flag_addr;
  uint32_t song_end_ms_offset;      // Offset inside *track_root_ptr_addr holding song end time (float ms)
  uint32_t star_3_mirror_offset;    // Offset inside *track_root_ptr_addr mirroring 3-star score (int32)
  uint32_t star_thresholds_offset;  // Offset inside *track_root_ptr_addr holding int32[6] (1*..5*, Gold*)
} GameProfile;

// Detect the running game's 9-char Game ID (e.g. "ULUS10418") from disc0:/UMD_DATA.BIN
int detect_game_id(char *out_id, int max_len);

// Resolve profile for detected Game ID (with optional INI overrides & pattern validation)
int resolve_game_profile(const char *game_id, const UDConfig *cfg, GameProfile *out_profile);

// Verify that instructions at all hook sites match expected MIPS opcodes before patching
int validate_profile_hooks(const GameProfile *profile);

#endif
