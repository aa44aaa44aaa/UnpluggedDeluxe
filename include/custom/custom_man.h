#ifndef CUSTOM_MANAGER_H
#define CUSTOM_MANAGER_H

#include "custom/custom_song.h"
#include "annotations.h"
#include "common.h"

#include <stddef.h>
#include <stdint.h>

typedef struct {
  char folder_dir[128];
  char rbu_name[64];
  char atm_name[64];
  char preview_name[64];
  uint8_t has_local_beatmatch;
  uint8_t is_customs_dir;
  uint8_t _pad[2];
} CustomPaths;

typedef struct {
  CustomSong customs[MAX_CUSTOMS];
  CustomPaths paths[MAX_CUSTOMS];
  uint32_t custom_count;
  char shared_beatmatch_path[MAX_FILE_PATH_LEN];
  char shared_preview_path[MAX_FILE_PATH_LEN];
} CustomManager;

void init_custom_manager(_out_ CustomManager *custom_man);
void discover_customs(_out_ CustomManager *custom_man);

int get_custom_index(const CustomManager *custom_man, const char *song_name);
CustomSong *get_custom(CustomManager *custom_man, const char *song_name);
const CustomPaths *get_custom_paths(const CustomManager *custom_man, const char *song_name);
int build_custom_file_path(const CustomPaths *paths, const char *filename, char *out, size_t out_size);

#endif
