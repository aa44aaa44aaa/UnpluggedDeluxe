#include "utils.h"
#include "common.h"
#include "log.h"

#include <pspuser.h>
#include <string.h>
#include <ctype.h>

static char g_dlc_directory[MAX_FILE_PATH_LEN] = "ms0:/PSP/GAME/ULUS10418/MUSIC/";

static void build_music_dir(char *out, size_t out_size, const char *dev, const char *gid) {
  if (!out || out_size < 40) return;
  out[0] = '\0';
  strncat(out, dev, out_size - 1);
  strncat(out, "/PSP/GAME/", out_size - strlen(out) - 1);
  strncat(out, gid, out_size - strlen(out) - 1);
  strncat(out, "/MUSIC/", out_size - strlen(out) - 1);
}

const char *get_dlc_directory(void) {
  return g_dlc_directory;
}

static int dir_exists(const char *path) {
  int d = sceIoDopen(path);
  if (d >= 0) {
    sceIoDclose(d);
    return 1;
  }
  return 0;
}

void init_dlc_directory(const char *plugin_dir, const char *game_id, const char *override_dir) {
  const char *gid = (game_id && game_id[0] != '\0' && strcmp(game_id, "UNKNOWN") != 0)
                      ? game_id
                      : "ULUS10418";

  // 1. Respect explicit user override from UnpluggedDeluxe.ini
  if (override_dir && override_dir[0] != '\0') {
    strncpy(g_dlc_directory, override_dir, sizeof(g_dlc_directory) - 2);
    g_dlc_directory[sizeof(g_dlc_directory) - 2] = '\0';
    size_t len = strlen(g_dlc_directory);
    if (len > 0 && g_dlc_directory[len - 1] != '/') {
      g_dlc_directory[len] = '/';
      g_dlc_directory[len + 1] = '\0';
    }
    ud_log("DLC directory (INI override): %s", g_dlc_directory);
    return;
  }

  // 2. Detect storage device preference from plugin_dir (supports PSP Go ef0:/ and ms0:/)
  const char *primary_dev = "ms0:";
  const char *secondary_dev = "ef0:";
  if (plugin_dir && strncmp(plugin_dir, "ef0:", 4) == 0) {
    primary_dev = "ef0:";
    secondary_dev = "ms0:";
  }

  char candidate[MAX_FILE_PATH_LEN];
  build_music_dir(candidate, sizeof(candidate), primary_dev, gid);
  if (dir_exists(candidate)) {
    strncpy(g_dlc_directory, candidate, sizeof(g_dlc_directory) - 1);
    g_dlc_directory[sizeof(g_dlc_directory) - 1] = '\0';
    ud_log("DLC directory detected: %s", g_dlc_directory);
    return;
  }

  char fallback[MAX_FILE_PATH_LEN];
  build_music_dir(fallback, sizeof(fallback), secondary_dev, gid);
  if (dir_exists(fallback)) {
    strncpy(g_dlc_directory, fallback, sizeof(g_dlc_directory) - 1);
    g_dlc_directory[sizeof(g_dlc_directory) - 1] = '\0';
    ud_log("DLC directory detected (secondary storage): %s", g_dlc_directory);
    return;
  }

  // Default to primary_dev even if folder doesn't exist yet
  strncpy(g_dlc_directory, candidate, sizeof(g_dlc_directory) - 1);
  g_dlc_directory[sizeof(g_dlc_directory) - 1] = '\0';
  ud_log("DLC directory (not found yet, default): %s", g_dlc_directory);
}

int create_custom_path(char const *custom_name, char *output) {
  if (!custom_name || !output) {
    return 1;
  }

  const size_t dir_len = strlen(g_dlc_directory);
  const size_t name_len = strlen(custom_name);
  const size_t path_len = dir_len + name_len * 2 + 6;

  if (path_len >= MAX_FILE_PATH_LEN) {
    return 1;
  }

  strcpy(output, g_dlc_directory);
  strcat(output, custom_name);
  strcat(output, "/");
  strcat(output, custom_name);
  strcat(output, ".rbu");

  return 0;
}

void to_lower_str(char *string) {
  if (!string) return;
  size_t str_len = strlen(string);
  for (size_t i = 0; i < str_len; ++i) {
    string[i] = (char)tolower((unsigned char)string[i]);
  }
}

void to_upper_str(char *string) {
  if (!string) return;
  size_t str_len = strlen(string);
  for (size_t i = 0; i < str_len; ++i) {
    string[i] = (char)toupper((unsigned char)string[i]);
  }
}

int extract_custom_name(char *filepath, char *custom_name) {
  if (!filepath || !custom_name) {
    return 1;
  }

  char *last_slash = strrchr(filepath, '/');
  if (!last_slash || last_slash == filepath) {
    return 1;
  }

  char *search = last_slash - 1;
  while (*search != '/' && search > filepath) {
    search--;
  }

  if (*search != '/') {
    return 1;
  }

  int copy_length = (int)(last_slash - search - 1);
  if (copy_length >= MAX_CUSTOM_LEN || copy_length <= 0) {
    return 1;
  }

  // Case-insensitive 'Z' prefix check
  if (toupper((unsigned char)search[1]) != 'Z') {
    return 1;
  }

  memcpy(custom_name, search + 1, (size_t)copy_length);
  custom_name[copy_length] = '\0';

  return 0;
}

int stricmp_fixed(const char *a, const char *b, size_t len) {
  for (size_t i = 0; i < len; ++i) {
    unsigned char ca = (unsigned char)tolower((unsigned char)a[i]);
    unsigned char cb = (unsigned char)tolower((unsigned char)b[i]);

    if (ca != cb) {
      return (int)ca - (int)cb;
    }
    if (ca == '\0') {
      break;
    }
  }
  return 0;
}

void extract_dir_from_path(const char *full_path, char *out_dir, size_t out_size) {
  if (!out_dir || out_size == 0) {
    return;
  }
  out_dir[0] = '\0';
  if (!full_path || full_path[0] == '\0') {
    return;
  }

  strncpy(out_dir, full_path, out_size - 1);
  out_dir[out_size - 1] = '\0';

  char *slash = strrchr(out_dir, '/');
  if (slash) {
    *(slash + 1) = '\0';
  } else {
    out_dir[0] = '\0';
  }
}
