#include "rbu/game_profile.h"
#include "rbu/game_mem.h"
#include "common.h"
#include "log.h"
#include "utils.h"

#include <pspuser.h>
#include <string.h>
#include <ctype.h>

static const GameProfile PROFILE_US_ULUS10418 = {
  .game_id               = "ULUS10418",
  .name                  = "Rock Band Unplugged (US)",
  .region                = GAME_REGION_US,
  .verified              = 1,

  .jal_open_async        = JAL_OPEN_ASYNC,
  .j_init_game           = J_INIT_GAME,
  .file_size_check_addr  = FILE_SIZE_CHECK_ADDR,
  .file_size_patch_instr = FILE_SIZE_PATCH_INSTR,
  .hash_check_addr       = HASH_CHECK_ADDR,
  .verify_files_func     = VERIFY_FILES_FUNC,
  .jal_verify_files      = JAL_VERIFY_FILES,

  .difficulty_ptr_addr   = 0x096E9B54U,
  .tempo_map_ptr_addr    = 0x096E9B94U,
  .measure_map_ptr_addr  = 0x096E9B98U,
  .beat_map_ptr_addr     = 0x096E9B9CU,
  .gem_root_ptr_addr     = 0x08B7CF14U,
  .track_root_ptr_addr   = 0x08B7D5A4U,

  .initial_track1_addr   = INITIAL_TRACK1_ADDR,
  .initial_track2_addr   = INITIAL_TRACK2_ADDR,
  .current_track_addr    = CURRENT_TRACK_ADDR,

  .song_count1_addr      = SONG_COUNT1_ADDR,
  .song_count2_addr      = SONG_COUNT2_ADDR,
  .song_info_last_addr   = SONG_INFO_LAST_ADDR,

  .dict_addr             = ENGLISH_DICT_ADDR,
  .dict_count_addr       = ENGLISH_DICT_COUNT_ADDR,
  .diff_offset           = ENGLISH_DIFF_OFFSET,
  .era_offset            = ENGLISH_ERA_OFFSET,
  .genre_offset          = ENGLISH_GENRE_OFFSET,

  .game_obj_ptr_addr      = 0x08B7D5A8U,
  .song_active_flag_addr  = 0x08B4E3B8U,
  .force_end_flag_addr    = 0x08B7D58CU,
  .song_end_ms_offset     = 0x124U,
  .star_3_mirror_offset   = 0x304U,
  .star_thresholds_offset = 0x30CU
};

// Placeholder profiles for EU/Lite regions so region detection works cleanly
// and refuses unsafe patching until verified offsets or INI overrides are supplied.
static const GameProfile PROFILE_EU_ULES01243 = {
  .game_id               = "ULES01243",
  .name                  = "Rock Band Unplugged (EU)",
  .region                = GAME_REGION_EU,
  .verified              = 0,
  .file_size_patch_instr = FILE_SIZE_PATCH_INSTR
};

static const GameProfile PROFILE_EU_ULES01242 = {
  .game_id               = "ULES01242",
  .name                  = "Rock Band Unplugged (EU Alt)",
  .region                = GAME_REGION_EU_ALT,
  .verified              = 0,
  .file_size_patch_instr = FILE_SIZE_PATCH_INSTR
};

static const GameProfile PROFILE_US_LITE_ULUS10467 = {
  .game_id               = "ULUS10467",
  .name                  = "Rock Band Unplugged Lite (US)",
  .region                = GAME_REGION_US_LITE,
  .verified              = 0,
  .file_size_patch_instr = FILE_SIZE_PATCH_INSTR
};

int detect_game_id(char *out_id, int max_len) {
  if (!out_id || max_len < 10) {
    return -1;
  }
  out_id[0] = '\0';

  SceUID fd = sceIoOpen("disc0:/UMD_DATA.BIN", PSP_O_RDONLY, 0777);
  if (fd >= 0) {
    char raw[16];
    int rd = sceIoRead(fd, raw, 10);
    sceIoClose(fd);
    if (rd >= 10) {
      int j = 0;
      for (int i = 0; i < 10 && j < 9; i++) {
        if (raw[i] == '-') continue;
        if (isalnum((unsigned char)raw[i])) {
          out_id[j++] = (char)toupper((unsigned char)raw[i]);
        }
      }
      out_id[j] = '\0';
      if (j == 9) {
        return 0;
      }
    }
  }

  // Fallback: check if US binary signature is present in memory
  uint32_t verify_jal = *(volatile uint32_t *)(JAL_VERIFY_FILES);
  if (verify_jal == MAKE_CALL(VERIFY_FILES_FUNC)) {
    strcpy(out_id, "ULUS10418");
    return 0;
  }

  strcpy(out_id, "UNKNOWN");
  return -1;
}

int resolve_game_profile(const char *game_id, const UDConfig *cfg, GameProfile *out_profile) {
  if (!out_profile) {
    return -1;
  }

  if (game_id && stricmp_fixed(game_id, "ULUS10418", 9) == 0) {
    *out_profile = PROFILE_US_ULUS10418;
  } else if (game_id && stricmp_fixed(game_id, "ULES01243", 9) == 0) {
    *out_profile = PROFILE_EU_ULES01243;
  } else if (game_id && stricmp_fixed(game_id, "ULES01242", 9) == 0) {
    *out_profile = PROFILE_EU_ULES01242;
  } else if (game_id && stricmp_fixed(game_id, "ULUS10467", 9) == 0) {
    *out_profile = PROFILE_US_LITE_ULUS10467;
  } else {
    // Unknown Game ID: check if US binary hooks match directly
    uint32_t verify_jal = *(volatile uint32_t *)(JAL_VERIFY_FILES);
    if (verify_jal == MAKE_CALL(VERIFY_FILES_FUNC)) {
      *out_profile = PROFILE_US_ULUS10418;
    } else {
      memset(out_profile, 0, sizeof(GameProfile));
      out_profile->game_id = "UNKNOWN";
      out_profile->name = "Unsupported Region/Version";
      out_profile->region = GAME_REGION_UNKNOWN;
      out_profile->verified = 0;
      return -1;
    }
  }

  // Apply optional INI overrides (allows testing new regions without recompiling)
  if (cfg) {
    int has_override = 0;
    if (cfg->ov_jal_open_async)    { out_profile->jal_open_async = cfg->ov_jal_open_async; has_override = 1; }
    if (cfg->ov_j_init_game)       { out_profile->j_init_game = cfg->ov_j_init_game; has_override = 1; }
    if (cfg->ov_file_size_check)   { out_profile->file_size_check_addr = cfg->ov_file_size_check; has_override = 1; }
    if (cfg->ov_hash_check)        { out_profile->hash_check_addr = cfg->ov_hash_check; has_override = 1; }
    if (cfg->ov_verify_files_func) { out_profile->verify_files_func = cfg->ov_verify_files_func; has_override = 1; }
    if (cfg->ov_jal_verify_files)  { out_profile->jal_verify_files = cfg->ov_jal_verify_files; has_override = 1; }

    if (has_override &&
        out_profile->jal_open_async &&
        out_profile->j_init_game &&
        out_profile->file_size_check_addr &&
        out_profile->hash_check_addr &&
        out_profile->verify_files_func &&
        out_profile->jal_verify_files) {
      out_profile->verified = 1;
      ud_log("Applied custom [offsets] overrides from UnpluggedDeluxe.ini");
    }
  }

  return out_profile->verified ? 0 : -1;
}

int validate_profile_hooks(const GameProfile *p) {
  if (!p || !p->verified) {
    ud_log("Profile '%s' (%s) does not have verified offsets; skipping patches safely.",
           p ? p->game_id : "NULL", p ? p->name : "NULL");
    return -1;
  }

  if (!IS_VALID_USER_PTR(p->jal_open_async) ||
      !IS_VALID_USER_PTR(p->j_init_game) ||
      !IS_VALID_USER_PTR(p->file_size_check_addr) ||
      !IS_VALID_USER_PTR(p->hash_check_addr) ||
      !IS_VALID_USER_PTR(p->verify_files_func) ||
      !IS_VALID_USER_PTR(p->jal_verify_files)) {
    ud_log("ERROR: One or more hook addresses are outside PSP user RAM!");
    return -1;
  }

  uint32_t instr_open   = *(volatile uint32_t *)(p->jal_open_async);
  uint32_t instr_init   = *(volatile uint32_t *)(p->j_init_game);
  uint32_t instr_verify = *(volatile uint32_t *)(p->jal_verify_files);
  uint32_t instr_fsize  = *(volatile uint32_t *)(p->file_size_check_addr);
  uint32_t instr_hash   = *(volatile uint32_t *)(p->hash_check_addr);

  ud_log("Hook probe [%s]: open=0x%08X init=0x%08X verify=0x%08X fsize=0x%08X hash=0x%08X",
         p->game_id,
         (unsigned int)instr_open,
         (unsigned int)instr_init,
         (unsigned int)instr_verify,
         (unsigned int)instr_fsize,
         (unsigned int)instr_hash);

  // JAL_OPEN_ASYNC must be a MIPS JAL instruction (opcode 0x03 -> 0x0Cxxxxxx)
  if ((instr_open & 0xFC000000U) != JAL_OPCODE) {
    ud_log("ERROR: Expected JAL at jal_open_async (0x%08X), found 0x%08X",
           (unsigned int)p->jal_open_async, (unsigned int)instr_open);
    return -1;
  }

  // JAL_VERIFY_FILES must be a JAL calling verify_files_func
  uint32_t expected_verify_jal = MAKE_CALL(p->verify_files_func);
  if (instr_verify != expected_verify_jal) {
    ud_log("ERROR: Expected JAL 0x%08X at jal_verify_files (0x%08X), found 0x%08X",
           (unsigned int)expected_verify_jal,
           (unsigned int)p->jal_verify_files,
           (unsigned int)instr_verify);
    return -1;
  }

  // J_INIT_GAME must be non-zero code (typically jr $t9 = 0x03200008 or a jump)
  if (instr_init == 0 || instr_init == 0xFFFFFFFFU) {
    ud_log("ERROR: Invalid instruction 0x%08X at j_init_game (0x%08X)",
           (unsigned int)instr_init, (unsigned int)p->j_init_game);
    return -1;
  }

  return 0;
}
