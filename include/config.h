#ifndef UD_CONFIG_H
#define UD_CONFIG_H

#include <stdint.h>
#include "common.h"

typedef struct {
  int enable_log;
  int debug_dump;
  int auto_end_song;
  int patch_song_duration;   // 1 = patch exact song_end_ms (removes 06:57 template length limit!)
  int patch_star_thresholds; // 1 = recalculate 1*-5* & Gold* score cutoffs from custom chart notes
  int disable_solos;
  int template_mode; // 0 = auto (0-DLC disc0), 1 = force 0-DLC disc0, 2 = force MS0 DLC
  int custom_icon;   // 1 = exclusive neon-cyan lightning icon for custom songs (0 = keep stock DLC arrow)
  int custom_tag_mode; // 0 = off (default, clean artist names), 1 = artist suffix, 2 = title prefix
  char custom_tag[16];
  int heap_size_kb;
  int lazy_heap; // 0 = auto (pre-alloc only if >= 28MB free), 1 = always lazy, 2 = force pre-alloc
  char custom_dir[MAX_FILE_PATH_LEN];

  // Optional [offsets] overrides for testing new regions/revisions without recompiling
  uint32_t ov_jal_open_async;
  uint32_t ov_j_init_game;
  uint32_t ov_file_size_check;
  uint32_t ov_hash_check;
  uint32_t ov_verify_files_func;
  uint32_t ov_jal_verify_files;
} UDConfig;

void config_set_defaults(UDConfig *cfg);
int config_load(const char *plugin_dir, UDConfig *cfg);

#endif
