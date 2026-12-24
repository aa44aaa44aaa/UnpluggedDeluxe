#include "config.h"
#include "utils.h"

#include <pspuser.h>
#include <string.h>
#include <ctype.h>

void config_set_defaults(UDConfig *cfg) {
  if (!cfg) {
    return;
  }
  memset(cfg, 0, sizeof(UDConfig));
  cfg->enable_log = 1;
  cfg->debug_dump = 0;
  cfg->auto_end_song = 1;
  cfg->patch_song_duration = 1;
  cfg->patch_star_thresholds = 1;
  cfg->disable_solos = 0;
  cfg->template_mode = 0;
  cfg->custom_icon = 1;
  cfg->custom_tag_mode = 0;
  strcpy(cfg->custom_tag, "[CUSTOM]");
  cfg->heap_size_kb = 320;
  cfg->lazy_heap = 0; // auto: pre-allocate if >=28MB free, otherwise allocate lazily on song load
}

static int parse_int(const char *s) {
  if (!s) return 0;
  int sign = 1;
  if (*s == '-') {
    sign = -1;
    s++;
  } else if (*s == '+') {
    s++;
  }
  int val = 0;
  while (*s >= '0' && *s <= '9') {
    val = val * 10 + (*s - '0');
    s++;
  }
  return val * sign;
}

static uint32_t parse_hex_u32(const char *s) {
  if (!s || s[0] == '\0') return 0;
  if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    s += 2;
  }
  uint32_t val = 0;
  while (*s) {
    char c = *s++;
    uint32_t d;
    if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
    else if (c >= 'a' && c <= 'f') d = (uint32_t)(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') d = (uint32_t)(c - 'A' + 10);
    else break;
    val = (val << 4) | d;
  }
  return val;
}

static void trim_whitespace(char *s) {
  if (!s) return;
  char *start = s;
  while (*start && isspace((unsigned char)*start)) {
    start++;
  }
  if (start != s) {
    memmove(s, start, strlen(start) + 1);
  }
  size_t len = strlen(s);
  while (len > 0 && isspace((unsigned char)s[len - 1])) {
    s[--len] = '\0';
  }
}

int config_load(const char *plugin_dir, UDConfig *cfg) {
  if (!cfg) {
    return -1;
  }
  config_set_defaults(cfg);

  if (!plugin_dir || plugin_dir[0] == '\0') {
    return -1;
  }

  char ini_path[MAX_FILE_PATH_LEN];
  size_t dir_len = strlen(plugin_dir);
  if (dir_len + 24 >= sizeof(ini_path)) {
    return -1;
  }

  strcpy(ini_path, plugin_dir);
  if (ini_path[dir_len - 1] != '/') {
    strcat(ini_path, "/");
  }
  strcat(ini_path, "UnpluggedDeluxe.ini");

  SceUID fd = sceIoOpen(ini_path, PSP_O_RDONLY, 0777);
  if (fd < 0) {
    return -1;
  }

  char buf[2048];
  int bytes_read = sceIoRead(fd, buf, sizeof(buf) - 1);
  sceIoClose(fd);

  if (bytes_read <= 0) {
    return -1;
  }
  buf[bytes_read] = '\0';

  char *line = buf;
  while (line && *line) {
    char *next = strchr(line, '\n');
    if (next) {
      *next = '\0';
      next++;
    }

    char *comment = strchr(line, '#');
    if (comment) *comment = '\0';
    comment = strchr(line, ';');
    if (comment) *comment = '\0';

    trim_whitespace(line);
    if (line[0] == '\0' || line[0] == '[') {
      line = next;
      continue;
    }

    char *eq = strchr(line, '=');
    if (eq) {
      *eq = '\0';
      char *key = line;
      char *val = eq + 1;
      trim_whitespace(key);
      trim_whitespace(val);

      if (stricmp_fixed(key, "enable_log", 32) == 0) {
        cfg->enable_log = parse_int(val) ? 1 : 0;
      } else if (stricmp_fixed(key, "debug_dump", 32) == 0) {
        cfg->debug_dump = parse_int(val) ? 1 : 0;
      } else if (stricmp_fixed(key, "auto_end_song", 32) == 0) {
        cfg->auto_end_song = parse_int(val) ? 1 : 0;
      } else if (stricmp_fixed(key, "patch_song_duration", 32) == 0) {
        cfg->patch_song_duration = parse_int(val) ? 1 : 0;
      } else if (stricmp_fixed(key, "patch_star_thresholds", 32) == 0) {
        cfg->patch_star_thresholds = parse_int(val) ? 1 : 0;
      } else if (stricmp_fixed(key, "disable_solos", 32) == 0) {
        cfg->disable_solos = parse_int(val) ? 1 : 0;
      } else if (stricmp_fixed(key, "template_mode", 32) == 0) {
        int tm = parse_int(val);
        if (tm >= 0 && tm <= 2) {
          cfg->template_mode = tm;
        }
      } else if (stricmp_fixed(key, "custom_icon", 32) == 0) {
        cfg->custom_icon = parse_int(val) ? 1 : 0;
      } else if (stricmp_fixed(key, "custom_tag_mode", 32) == 0) {
        int m = parse_int(val);
        if (m >= 0 && m <= 2) {
          cfg->custom_tag_mode = m;
        }
      } else if (stricmp_fixed(key, "custom_tag", 32) == 0) {
        strncpy(cfg->custom_tag, val, sizeof(cfg->custom_tag) - 1);
        cfg->custom_tag[sizeof(cfg->custom_tag) - 1] = '\0';
      } else if (stricmp_fixed(key, "heap_size_kb", 32) == 0) {
        int kb = parse_int(val);
        if (kb >= 128 && kb <= 1024) {
          cfg->heap_size_kb = kb;
        }
      } else if (stricmp_fixed(key, "lazy_heap", 32) == 0) {
        int mode = parse_int(val);
        if (mode >= 0 && mode <= 2) {
          cfg->lazy_heap = mode;
        }
      } else if (stricmp_fixed(key, "custom_dir", 32) == 0) {
        strncpy(cfg->custom_dir, val, sizeof(cfg->custom_dir) - 1);
        cfg->custom_dir[sizeof(cfg->custom_dir) - 1] = '\0';
      } else if (stricmp_fixed(key, "jal_open_async", 32) == 0) {
        cfg->ov_jal_open_async = parse_hex_u32(val);
      } else if (stricmp_fixed(key, "j_init_game", 32) == 0) {
        cfg->ov_j_init_game = parse_hex_u32(val);
      } else if (stricmp_fixed(key, "file_size_check_addr", 32) == 0) {
        cfg->ov_file_size_check = parse_hex_u32(val);
      } else if (stricmp_fixed(key, "hash_check_addr", 32) == 0) {
        cfg->ov_hash_check = parse_hex_u32(val);
      } else if (stricmp_fixed(key, "verify_files_func", 32) == 0) {
        cfg->ov_verify_files_func = parse_hex_u32(val);
      } else if (stricmp_fixed(key, "jal_verify_files", 32) == 0) {
        cfg->ov_jal_verify_files = parse_hex_u32(val);
      }
    }

    line = next;
  }

  return 0;
}
