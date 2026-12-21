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

void discover_customs(CustomManager *custom_man) {
  if (!custom_man) {
    return;
  }

  const char *dlc_dir = get_dlc_directory();
  int dir_id = sceIoDopen(dlc_dir);
  if (dir_id < 0) {
    ud_log("Could not open DLC directory '%s' (err=0x%08X)", dlc_dir, (unsigned int)dir_id);
    return;
  }

  SceIoDirent dir_ent;
  char custom_path[MAX_FILE_PATH_LEN];

  memset(&dir_ent, 0, sizeof(SceIoDirent));
  while (sceIoDread(dir_id, &dir_ent) > 0) {
    if (custom_man->custom_count >= MAX_CUSTOMS) {
      ud_log("Reached MAX_CUSTOMS limit (%d), ignoring remaining folders.", MAX_CUSTOMS);
      break;
    }

    // Skip ".", "..", macOS hidden files ("._*"), and non-directories
    if (dir_ent.d_name[0] == '.' || !FIO_S_ISDIR(dir_ent.d_stat.st_mode)) {
      memset(&dir_ent, 0, sizeof(SceIoDirent));
      continue;
    }

    // All custom song folders must be prefixed with 'Z' (case-insensitive)
    if (toupper((unsigned char)dir_ent.d_name[0]) != 'Z') {
      memset(&dir_ent, 0, sizeof(SceIoDirent));
      continue;
    }

    CustomSong *custom = &custom_man->customs[custom_man->custom_count];
    memset(custom, 0, sizeof(CustomSong));

    strncpy(custom->name_internal, dir_ent.d_name, MAX_CUSTOM_LEN - 1);
    custom->name_internal[MAX_CUSTOM_LEN - 1] = '\0';

    // Ensure uppercase folder/file name when building .rbu path
    char upper_name[MAX_CUSTOM_LEN];
    strncpy(upper_name, custom->name_internal, MAX_CUSTOM_LEN - 1);
    upper_name[MAX_CUSTOM_LEN - 1] = '\0';
    to_upper_str(upper_name);

    if (create_custom_path(upper_name, custom_path) != 0) {
      ud_log("Skipping custom '%s': path too long", custom->name_internal);
      memset(&dir_ent, 0, sizeof(SceIoDirent));
      continue;
    }

    // RBU expects internal song name to be lowercase
    to_lower_str(custom->name_internal);

    int custom_fid = sceIoOpen(custom_path, PSP_O_RDONLY, 0777);
    if (custom_fid < 0) {
      // Fallback: try exact directory casing if uppercase didn't match
      create_custom_path(dir_ent.d_name, custom_path);
      custom_fid = sceIoOpen(custom_path, PSP_O_RDONLY, 0777);
    }

    if (custom_fid < 0) {
      ud_log("Warning: Missing .rbu for custom '%s' (%s), using fallback metadata",
             dir_ent.d_name, custom_path);
      strncpy(custom->display_name, dir_ent.d_name, MAX_CUSTOM_LEN - 1);
      strcpy(custom->artist_name, "UNKNOWN");
      custom->difficulty = 0;
      custom->genre = 0;
      custom->era = 0;
      custom->initial_track = 0;
    } else {
      int rd = sceIoRead(custom_fid, &custom->version, CUSTOM_LOAD_SIZE);
      sceIoClose(custom_fid);

      if (rd < (int)(sizeof(int) + MAX_CUSTOM_LEN * 2)) {
        ud_log("Warning: Short read (%d bytes) for '%s'", rd, custom_path);
      }

      // Guarantee null termination on display/artist strings
      custom->display_name[MAX_CUSTOM_LEN - 1] = '\0';
      custom->artist_name[MAX_CUSTOM_LEN - 1] = '\0';
      if (custom->display_name[0] == '\0') {
        strncpy(custom->display_name, dir_ent.d_name, MAX_CUSTOM_LEN - 1);
      }
      if (custom->artist_name[0] == '\0') {
        strcpy(custom->artist_name, "UNKNOWN");
      }

      // Clamp metadata indices so malformed .rbu files never index out of bounds
      if (custom->difficulty < 0 || custom->difficulty > DIFFICULTY_MAX) custom->difficulty = 0;
      if (custom->era < 0 || custom->era > ERA_MAX) custom->era = 0;
      if (custom->genre < 0 || custom->genre > GENRE_MAX) custom->genre = 0;
      if (custom->initial_track < 0 || custom->initial_track > 3) custom->initial_track = 0;
    }

    ud_log("Located custom [%u]: %s - %s (id=%s, v%d)",
           (unsigned int)custom_man->custom_count,
           custom->display_name, custom->artist_name,
           custom->name_internal, custom->version);

    // Quick sanity check for required .ATM and optional _PREVIEW.AT3 files
    SceIoStat st;
    size_t dlc_len = strlen(dlc_dir);
    size_t un_len = strlen(upper_name);
    if (dlc_len + un_len * 2 + 16 < sizeof(custom_path)) {
      strcpy(custom_path, dlc_dir);
      strcat(custom_path, upper_name);
      strcat(custom_path, "/");
      strcat(custom_path, upper_name);
      strcat(custom_path, ".ATM");
      if (sceIoGetstat(custom_path, &st) < 0) {
        ud_log("  WARNING: Missing audio file '%s'!", custom_path);
      }

      strcpy(custom_path, dlc_dir);
      strcat(custom_path, upper_name);
      strcat(custom_path, "/");
      strcat(custom_path, upper_name);
      strcat(custom_path, "_PREVIEW.AT3");
      if (sceIoGetstat(custom_path, &st) < 0) {
        ud_log("  Note: '%s' missing (preview fallback will be used on selection)", custom_path);
      }
    }

    custom_man->custom_count++;
    memset(&dir_ent, 0, sizeof(SceIoDirent));
  }

  sceIoDclose(dir_id);
  ud_log("Total custom songs discovered: %u", (unsigned int)custom_man->custom_count);
}

CustomSong *get_custom(CustomManager *custom_man, const char *song_name) {
  if (!custom_man || !song_name) {
    return NULL;
  }

  for (uint32_t i = 0; i < custom_man->custom_count && i < MAX_CUSTOMS; i++) {
    CustomSong *cur_song = &custom_man->customs[i];
    if (cur_song->name_internal[0] != '\0' &&
        stricmp_fixed(cur_song->name_internal, song_name, MAX_CUSTOM_LEN) == 0) {
      return cur_song;
    }
  }

  return NULL;
}
