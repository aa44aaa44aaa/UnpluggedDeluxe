#include "custom/custom_man.h"
#include "rbu/game_mem.h"
#include "common.h"
#include "utils.h"
#include "log.h"

#include <stddef.h>
#include <string.h>
#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <pspuser.h>

void init_custom_manager(CustomManager *custom_man) {
  if (!custom_man) {
    return;
  }
  memset(custom_man, 0, sizeof(CustomManager));
}

static int str_ends_with_ci(const char *s, const char *suffix) {
  if (!s || !suffix) return 0;
  size_t slen = strlen(s);
  size_t xlen = strlen(suffix);
  if (xlen > slen) return 0;
  return stricmp_fixed(s + slen - xlen, suffix, xlen) == 0;
}

int build_custom_file_path(const CustomPaths *paths, const char *filename, char *out, size_t out_size) {
  if (!paths || !filename || filename[0] == '\0' || !out || out_size == 0) {
    return -1;
  }
  size_t dlen = strlen(paths->folder_dir);
  size_t flen = strlen(filename);
  if (dlen + flen + 1 >= out_size) {
    return -1;
  }
  strcpy(out, paths->folder_dir);
  strcat(out, filename);
  return 0;
}

static void derive_customs_dir(const char *dlc_dir, char *out_dir, size_t out_size) {
  out_dir[0] = '\0';
  if (!dlc_dir || out_size < 16) return;

  strncpy(out_dir, dlc_dir, out_size - 1);
  out_dir[out_size - 1] = '\0';

  // Replace trailing "/MUSIC/" with "/CUSTOMS/"
  size_t len = strlen(out_dir);
  if (len >= 7 && stricmp_fixed(out_dir + len - 7, "/MUSIC/", 7) == 0) {
    out_dir[len - 7] = '\0';
    if (strlen(out_dir) + 10 < out_size) {
      strcat(out_dir, "/CUSTOMS/");
      return;
    }
  }
  out_dir[0] = '\0';
}

static uint16_t fnv1a_16_ci(const char *s) {
  uint32_t h = 2166136261U;
  if (s) {
    for (size_t i = 0; s[i] != '\0'; i++) {
      h ^= (uint32_t)(unsigned char)tolower((unsigned char)s[i]);
      h *= 16777619U;
    }
  }
  return (uint16_t)((h >> 16) ^ (h & 0xFFFFU));
}

/*
 * Build a compact virtual internal ID (strictly <= 18 lowercase alphanumeric chars,
 * shorter than stock 19-char YOURENOROCKNROLLFUN).
 * RBU builds "ms0:/PSP/GAME/ULUS10418/MUSIC/%s/%s_PREVIEW.AT3" in a fixed stack
 * buffer (~90 B); IDs >= 25 chars overflow that buffer and crash Quickplay/ATM load!
 * Our VFS maps the short virtual ID transparently to the real folder on disk.
 */
#define MAX_GAME_INTERNAL_ID 18U

static void make_internal_id(const char *folder_name, char *out_id, size_t out_size) {
  if (!out_id || out_size < 8) return;
  out_id[0] = '\0';
  if (!folder_name || folder_name[0] == '\0') {
    return;
  }

  char full[MAX_CUSTOM_LEN];
  size_t pos = 0;
  // Ensure every custom internal ID starts with 'z' so it never collides with official songs
  if (tolower((unsigned char)folder_name[0]) != 'z') {
    full[pos++] = 'z';
  }
  for (size_t i = 0; folder_name[i] != '\0' && pos < sizeof(full) - 1; i++) {
    unsigned char c = (unsigned char)folder_name[i];
    if (isalnum(c)) {
      full[pos++] = (char)tolower(c);
    }
  }
  full[pos] = '\0';

  size_t cap = (out_size - 1 < MAX_GAME_INTERNAL_ID) ? (out_size - 1) : MAX_GAME_INTERNAL_ID;
  if (pos <= cap) {
    memcpy(out_id, full, pos + 1);
    return;
  }

  // Long folder name: keep first (cap - 4) alnum chars + 4 hex hash chars (always <= 18 chars)
  static const char HEX[] = "0123456789abcdef";
  uint16_t h16 = fnv1a_16_ci(folder_name);
  size_t prefix = (cap > 4) ? (cap - 4) : 0;
  memcpy(out_id, full, prefix);
  out_id[prefix + 0] = HEX[(h16 >> 12) & 0xFU];
  out_id[prefix + 1] = HEX[(h16 >> 8) & 0xFU];
  out_id[prefix + 2] = HEX[(h16 >> 4) & 0xFU];
  out_id[prefix + 3] = HEX[h16 & 0xFU];
  out_id[prefix + 4] = '\0';
}

static void scan_custom_entry(CustomManager *custom_man, const char *base_dir,
                              const char *folder_name, int is_customs_dir) {
  if (custom_man->custom_count >= MAX_CUSTOMS) {
    return;
  }

  char internal_id[MAX_CUSTOM_LEN];
  make_internal_id(folder_name, internal_id, sizeof(internal_id));
  if (internal_id[0] == '\0') {
    return;
  }

  // Avoid duplicates if the same song exists in both CUSTOMS/ and MUSIC/Z*
  if (get_custom_index(custom_man, internal_id) >= 0) {
    return;
  }

  char folder_path[128];
  if (strlen(base_dir) + strlen(folder_name) + 2 >= sizeof(folder_path)) {
    ud_log("Skipping custom '%s': folder path too long", folder_name);
    return;
  }
  strcpy(folder_path, base_dir);
  strcat(folder_path, folder_name);
  strcat(folder_path, "/");

  int sub_id = sceIoDopen(folder_path);
  if (sub_id < 0) {
    return;
  }

  CustomPaths paths;
  memset(&paths, 0, sizeof(paths));
  strcpy(paths.folder_dir, folder_path);
  paths.is_customs_dir = (uint8_t)(is_customs_dir ? 1 : 0);

  SceIoDirent ent;
  memset(&ent, 0, sizeof(ent));
  while (sceIoDread(sub_id, &ent) > 0) {
    if (ent.d_name[0] == '.' || FIO_S_ISDIR(ent.d_stat.st_mode)) {
      memset(&ent, 0, sizeof(ent));
      continue;
    }

    if (str_ends_with_ci(ent.d_name, ".RBU")) {
      if (paths.rbu_name[0] == '\0' || stricmp_fixed(ent.d_name, folder_name, strlen(folder_name)) == 0) {
        strncpy(paths.rbu_name, ent.d_name, sizeof(paths.rbu_name) - 1);
      }
    } else if (str_ends_with_ci(ent.d_name, ".ATM")) {
      if (paths.atm_name[0] == '\0' || stricmp_fixed(ent.d_name, folder_name, strlen(folder_name)) == 0) {
        strncpy(paths.atm_name, ent.d_name, sizeof(paths.atm_name) - 1);
      }
    } else if (str_ends_with_ci(ent.d_name, ".AT3")) {
      // Prefer song-specific preview over leftover template CONSTANTMOTION_PREVIEW.AT3
      int is_cm_preview = (stricmp_fixed(ent.d_name, "CONSTANTMOTION_PREVIEW.AT3", 26) == 0);
      if (paths.preview_name[0] == '\0' || !is_cm_preview) {
        strncpy(paths.preview_name, ent.d_name, sizeof(paths.preview_name) - 1);
      }
    } else if (stricmp_fixed(ent.d_name, "BEATMATCH.STR.EDAT", 18) == 0) {
      paths.has_local_beatmatch = 1;
    }
    memset(&ent, 0, sizeof(ent));
  }
  sceIoDclose(sub_id);

  // Skip empty/non-song folders cleanly
  if (paths.rbu_name[0] == '\0' && paths.atm_name[0] == '\0') {
    ud_log("Skipping '%s': no .RBU or .ATM found", folder_path);
    return;
  }

  CustomSong *custom = &custom_man->customs[custom_man->custom_count];
  memset(custom, 0, sizeof(CustomSong));
  strncpy(custom->name_internal, internal_id, MAX_CUSTOM_LEN - 1);
  custom->name_internal[MAX_CUSTOM_LEN - 1] = '\0';

  char full_rbu[MAX_FILE_PATH_LEN];
  if (build_custom_file_path(&paths, paths.rbu_name, full_rbu, sizeof(full_rbu)) == 0) {
    int fid = sceIoOpen(full_rbu, PSP_O_RDONLY, 0777);
    if (fid >= 0) {
      int rd = sceIoRead(fid, &custom->version, CUSTOM_LOAD_SIZE);
      sceIoClose(fid);
      if (rd < (int)(sizeof(int) + MAX_CUSTOM_LEN * 2)) {
        ud_log("Warning: Short read (%d bytes) for '%s'", rd, full_rbu);
      }
    }
  } else {
    ud_log("Warning: Missing .RBU in '%s', using fallback metadata", folder_path);
  }

  // Guarantee null termination and safe metadata bounds
  custom->display_name[MAX_CUSTOM_LEN - 1] = '\0';
  custom->artist_name[MAX_CUSTOM_LEN - 1] = '\0';
  if (custom->display_name[0] == '\0') {
    strncpy(custom->display_name, folder_name, MAX_CUSTOM_LEN - 1);
  }
  if (custom->artist_name[0] == '\0') {
    strcpy(custom->artist_name, "UNKNOWN");
  }
  if (custom->difficulty < 0 || custom->difficulty > DIFFICULTY_MAX) custom->difficulty = 0;
  if (custom->era < 0 || custom->era > ERA_MAX) custom->era = 0;
  if (custom->genre < 0 || custom->genre > GENRE_MAX) custom->genre = 0;
  if (custom->initial_track < 0 || custom->initial_track > 3) custom->initial_track = 0;

  custom_man->paths[custom_man->custom_count] = paths;

  ud_log("Located custom [%u]: %s - %s (id=%s, v%d, src=%s, bm=%s, prev=%s)",
         (unsigned int)custom_man->custom_count,
         custom->display_name, custom->artist_name,
         custom->name_internal, custom->version,
         is_customs_dir ? "CUSTOMS" : "MUSIC",
         paths.has_local_beatmatch ? "local" : "virtual",
         paths.preview_name[0] ? paths.preview_name : "fallback");

  if (paths.atm_name[0] == '\0') {
    ud_log("  WARNING: Missing .ATM audio file in '%s'!", folder_path);
  }

  custom_man->custom_count++;
}

static void probe_shared_dlc_template(CustomManager *custom_man, const char *dlc_dir,
                                      const char *folder_name) {
  int is_cm = (stricmp_fixed(folder_name, "CONSTANTMOTION", 14) == 0);
  if (custom_man->shared_beatmatch_path[0] != '\0' && !is_cm) {
    return;
  }

  char bm_path[MAX_FILE_PATH_LEN];
  if (strlen(dlc_dir) + strlen(folder_name) + 24 >= sizeof(bm_path)) {
    return;
  }
  strcpy(bm_path, dlc_dir);
  strcat(bm_path, folder_name);
  strcat(bm_path, "/BEATMATCH.STR.EDAT");

  SceIoStat st;
  if (sceIoGetstat(bm_path, &st) >= 0) {
    strcpy(custom_man->shared_beatmatch_path, bm_path);

    // Also try to grab matching preview from this DLC folder
    char prev_path[MAX_FILE_PATH_LEN];
    if (strlen(dlc_dir) + strlen(folder_name) * 2 + 16 < sizeof(prev_path)) {
      strcpy(prev_path, dlc_dir);
      strcat(prev_path, folder_name);
      strcat(prev_path, "/");
      strcat(prev_path, folder_name);
      strcat(prev_path, "_PREVIEW.AT3");
      if (sceIoGetstat(prev_path, &st) >= 0) {
        strcpy(custom_man->shared_preview_path, prev_path);
      }
    }
  }
}

static void sort_customs_alphabetically(CustomManager *custom_man) {
  if (!custom_man || custom_man->custom_count < 2) {
    return;
  }
  for (uint32_t i = 0; i < custom_man->custom_count - 1; i++) {
    for (uint32_t j = i + 1; j < custom_man->custom_count; j++) {
      if (stricmp_fixed(custom_man->customs[i].display_name,
                        custom_man->customs[j].display_name, MAX_CUSTOM_LEN) > 0) {
        CustomSong tmp_song = custom_man->customs[i];
        CustomPaths tmp_path = custom_man->paths[i];
        custom_man->customs[i] = custom_man->customs[j];
        custom_man->paths[i] = custom_man->paths[j];
        custom_man->customs[j] = tmp_song;
        custom_man->paths[j] = tmp_path;
      }
    }
  }
}

void discover_customs(CustomManager *custom_man) {
  if (!custom_man) {
    return;
  }

  const char *dlc_dir = get_dlc_directory();

  // 1. Scan clean drop-in CUSTOMS/ folder first (no Z prefix or template files needed!)
  char customs_dir[MAX_FILE_PATH_LEN];
  derive_customs_dir(dlc_dir, customs_dir, sizeof(customs_dir));
  if (customs_dir[0] != '\0') {
    int cdir_id = sceIoDopen(customs_dir);
    if (cdir_id >= 0) {
      ud_log("Scanning drop-in customs directory: %s", customs_dir);
      SceIoDirent ent;
      memset(&ent, 0, sizeof(ent));
      while (sceIoDread(cdir_id, &ent) > 0) {
        if (custom_man->custom_count >= MAX_CUSTOMS) {
          ud_log("Reached MAX_CUSTOMS limit (%d).", MAX_CUSTOMS);
          break;
        }
        if (ent.d_name[0] != '.' && FIO_S_ISDIR(ent.d_stat.st_mode)) {
          // Skip temporary rbmulti song-transfer staging/backup directories
          if (stricmp_fixed(ent.d_name, "TMP_", 4) != 0 &&
              stricmp_fixed(ent.d_name, "COPIA_", 6) != 0) {
            scan_custom_entry(custom_man, customs_dir, ent.d_name, 1);
          }
        }
        memset(&ent, 0, sizeof(ent));
      }
      sceIoDclose(cdir_id);
    }
  }

  // 2. Scan MUSIC/ for both legacy Z* custom folders AND any installed DLC for shared virtual template
  int dir_id = sceIoDopen(dlc_dir);
  if (dir_id < 0) {
    ud_log("DLC directory '%s' not found (0-DLC mode ready)", dlc_dir);
  } else {
    SceIoDirent dir_ent;
    memset(&dir_ent, 0, sizeof(dir_ent));
    while (sceIoDread(dir_id, &dir_ent) > 0) {
      if (dir_ent.d_name[0] == '.' || !FIO_S_ISDIR(dir_ent.d_stat.st_mode)) {
        memset(&dir_ent, 0, sizeof(dir_ent));
        continue;
      }

      if (toupper((unsigned char)dir_ent.d_name[0]) == 'Z') {
        if (custom_man->custom_count < MAX_CUSTOMS) {
          scan_custom_entry(custom_man, dlc_dir, dir_ent.d_name, 0);
        }
      } else {
        probe_shared_dlc_template(custom_man, dlc_dir, dir_ent.d_name);
      }

      memset(&dir_ent, 0, sizeof(dir_ent));
    }
    sceIoDclose(dir_id);
  }

  sort_customs_alphabetically(custom_man);

  if (custom_man->shared_beatmatch_path[0] != '\0') {
    ud_log("Shared virtual DLC template: %s", custom_man->shared_beatmatch_path);
  } else {
    ud_log("No DLC template in MUSIC/; will use disc0: AQUALUNG template (0-DLC mode)");
  }
  ud_log("Total custom songs discovered: %u", (unsigned int)custom_man->custom_count);
}

int get_custom_index(const CustomManager *custom_man, const char *song_name) {
  if (!custom_man || !song_name) {
    return -1;
  }
  for (uint32_t i = 0; i < custom_man->custom_count && i < MAX_CUSTOMS; i++) {
    const CustomSong *cur_song = &custom_man->customs[i];
    if (cur_song->name_internal[0] != '\0' &&
        stricmp_fixed(cur_song->name_internal, song_name, MAX_CUSTOM_LEN) == 0) {
      return (int)i;
    }
  }
  return -1;
}

CustomSong *get_custom(CustomManager *custom_man, const char *song_name) {
  int idx = get_custom_index(custom_man, song_name);
  return (idx >= 0) ? &custom_man->customs[idx] : NULL;
}

const CustomPaths *get_custom_paths(const CustomManager *custom_man, const char *song_name) {
  int idx = get_custom_index(custom_man, song_name);
  return (idx >= 0) ? &custom_man->paths[idx] : NULL;
}
