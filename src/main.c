#include <pspsdk.h>
#include <pspuser.h>
#include <pspctrl.h>
#include <pspdisplay.h>
#include <stdio.h>
#include <ctype.h>
#include <string.h>

#include "rbu/song_info.h"
#include "rbu/game_mem.h"
#include "rbu/game_profile.h"
#include "rbu/tempo.h"
#include "rbu/beat.h"
#include "rbu/measure.h"
#include "custom/custom_song.h"
#include "custom/custom_man.h"
#include "custom/custom_loader.h"
#include "allocation/bump_alloc.h"
#include "allocation/pspmalloc.h"
#include "common.h"
#include "config.h"
#include "log.h"
#include "utils.h"

// Define the name of the game's main module here
#define MODULE_NAME_INTERNAL "\"rockband\""

// This is the name of this module that will be presented to the PSP OS.
#define MODULE_NAME "UnpluggedDeluxe"

#define MODULE_VERSION_MAJOR 2
#define MODULE_VERSION_MINOR 5

PSP_MODULE_INFO(MODULE_NAME, 0, MODULE_VERSION_MAJOR, MODULE_VERSION_MINOR);
// CRITICAL: Never let newlib reserve user RAM in a game plugin!
// PSP_HEAP_SIZE_MAX() in upstream starved Rock Band Unplugged on 24MB user RAM.
PSP_HEAP_SIZE_KB(0);

// Imports from src/imports.S & src/hook_game_init.S
extern void sceKernelDcacheWritebackInvalidateAll(void);
extern void sceKernelIcacheInvalidateAll(void);
extern void h_game_init(void);

#define UD_CUSTOM_FLAG_BIT 0x00100000U

static int bPPSSPP = 0;
static volatile int g_running = 1;
static SceUID g_end_song_thid = -1;
static volatile uint32_t *g_boot_ipc = NULL;

static char g_plugin_dir[MAX_FILE_PATH_LEN] __attribute__((aligned(4)));
static char g_game_id[16] __attribute__((aligned(4)));
static UDConfig g_config __attribute__((aligned(4)));
static GameProfile g_profile __attribute__((aligned(4)));

static char last_file[MAX_FILE_PATH_LEN] __attribute__((aligned(4)));
static void *fixed_heap __attribute__((aligned(4))) = NULL;
static size_t fixed_heap_size = 0;
static uint8_t **g_safe_dict_table __attribute__((aligned(4))) = NULL;
static uint32_t *g_safe_dict_aux2 __attribute__((aligned(4))) = NULL;
static uint32_t *g_safe_dict_aux3 __attribute__((aligned(4))) = NULL;
static uint32_t g_safe_dict_cap = 0;
static char g_tagged_titles[MAX_CUSTOMS][64] __attribute__((aligned(4)));
static char g_tagged_artists[MAX_CUSTOMS][64] __attribute__((aligned(4)));
static BumpAllocator allocator __attribute__((aligned(4)));
static CustomManager custom_man __attribute__((aligned(4)));
static int g_using_disc_template = 0;
static volatile int g_customs_injected = 0;
static int g_orig_song_count = -1;
static int g_orig_text_count = -1;

static const char *DISC_TEMPLATE_BEATMATCH = "disc0:/PSP_GAME/USRDIR/MUSIC/AQUALUNG/BEATMATCH.STR";
static const char *DISC_TEMPLATE_PREVIEW   = "disc0:/PSP_GAME/USRDIR/MUSIC/AQUALUNG/AQUALUNG_PREVIEW.AT3";

static int main_init(void);

static uint32_t hash_custom_song_id(const char *internal_name) {
  // Deterministic 32-bit FNV-1a hash of lowercase internal_name so every custom song
  // keeps its own permanent save-file slot even when songs are added/removed/reordered.
  uint32_t h = 0x811C9DC5U;
  const char *prefix = "UD:";
  while (*prefix) {
    h ^= (uint8_t)(*prefix++);
    h *= 0x01000193U;
  }
  if (internal_name) {
    while (*internal_name) {
      unsigned char c = (unsigned char)(*internal_name++);
      if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
      h ^= (uint32_t)c;
      h *= 0x01000193U;
    }
  }
  // Keep bit 31 set and bit 0 set (avoid 0 and 0xFFFFFFFF and low disc IDs)
  h |= 0x80000001U;
  if (h == 0xFFFFFFFFU) h = 0x8000FFFFU;
  return h;
}

static void format_custom_badge(char *dst, size_t dst_size, const char *base,
                                const char *tag, int prepend) {
  if (!dst || dst_size == 0) return;
  dst[0] = '\0';
  if (!base) base = "";
  if (!tag || tag[0] == '\0') {
    strncpy(dst, base, dst_size - 1);
    dst[dst_size - 1] = '\0';
    return;
  }
  if (prepend) {
    strncpy(dst, tag, dst_size - 1);
    dst[dst_size - 1] = '\0';
    if (strlen(dst) + 1 < dst_size) strcat(dst, " ");
    strncat(dst, base, dst_size - strlen(dst) - 1);
  } else {
    strncpy(dst, base, dst_size - 1);
    dst[dst_size - 1] = '\0';
    if (strlen(dst) + 1 < dst_size) strcat(dst, " ");
    strncat(dst, tag, dst_size - strlen(dst) - 1);
  }
}

static void probe_star_thresholds_region(const char *label, uint32_t start_addr, uint32_t size_bytes, int max_hits) {
  if (!IS_VALID_USER_PTR(start_addr) || start_addr > (PSP_USER_MEM_END - size_bytes)) {
    return;
  }
  int hits = 0;
  for (uint32_t off = 0; off + 24 <= size_bytes && hits < max_hits; off += 4) {
    uint32_t addr = start_addr + off;
    int32_t a0 = *(volatile int32_t *)(addr + 0);
    int32_t a1 = *(volatile int32_t *)(addr + 4);
    int32_t a2 = *(volatile int32_t *)(addr + 8);
    int32_t a3 = *(volatile int32_t *)(addr + 12);
    int32_t a4 = *(volatile int32_t *)(addr + 16);
    int32_t a5 = *(volatile int32_t *)(addr + 20);

    // Pattern A: 5 strictly increasing int32 star cutoffs [1*..5*] (+ optional Gold*)
    if (a0 >= 500 && a0 <= 250000 &&
        a1 > a0 && a2 > a1 && a3 > a2 && a4 > a3 && a4 <= 3000000 &&
        a1 <= a0 * 8 && a2 <= a1 * 4 && a3 <= a2 * 3 && a4 <= a3 * 3) {
      ud_log("  [STAR_INT] %s+0x%X (0x%08X): [%d, %d, %d, %d, %d, %d]",
             label, (unsigned int)off, (unsigned int)addr,
             (int)a0, (int)a1, (int)a2, (int)a3, (int)a4, (int)a5);
      hits++;
      off += 16;
      continue;
    }

    // Pattern B: 5 strictly increasing float star cutoffs in [512..2097152]
    uint32_t u0 = (uint32_t)a0, u1 = (uint32_t)a1, u2 = (uint32_t)a2, u3 = (uint32_t)a3, u4 = (uint32_t)a4;
    if (u0 >= 0x44000000U && u0 <= 0x49000000U &&
        u1 > u0 && u2 > u1 && u3 > u2 && u4 > u3 && u4 <= 0x4A000000U) {
      union { uint32_t u; float f; } c0, c1, c2, c3, c4;
      c0.u = u0; c1.u = u1; c2.u = u2; c3.u = u3; c4.u = u4;
      int f0 = (int)c0.f, f1 = (int)c1.f, f2 = (int)c2.f, f3 = (int)c3.f, f4 = (int)c4.f;
      if (f1 > f0 && f2 > f1 && f3 > f2 && f4 > f3 &&
          f1 <= f0 * 8 && f2 <= f1 * 4 && f3 <= f2 * 3 && f4 <= f3 * 3) {
        ud_log("  [STAR_FLT] %s+0x%X (0x%08X): [%d, %d, %d, %d, %d]",
               label, (unsigned int)off, (unsigned int)addr, f0, f1, f2, f3, f4);
        hits++;
        off += 16;
      }
    }
  }
}

static void probe_score_candidates(const char *when) {
  if (!g_config.debug_dump) {
    return;
  }
  ud_log("=== PROBE_STARS (%s) ===", when);
  if (IS_VALID_USER_PTR(g_profile.track_root_ptr_addr)) {
    uint32_t tr = *(volatile uint32_t *)(g_profile.track_root_ptr_addr);
    probe_star_thresholds_region("track_root", tr, 0x800, 12);
    // Log mid-range int32 base_points candidates inside track_root+0x000..0x320
    if (IS_VALID_USER_PTR(tr) && tr < PSP_USER_MEM_END - 0x320U) {
      int n = 0;
      for (uint32_t off = 0; off < 0x320U && n < 16; off += 4) {
        int32_t v = *(volatile int32_t *)(tr + off);
        if (v >= 5000 && v <= 500000) {
          ud_log("  [TR_INT] track_root+0x%03X = %d (0x%08X)", (unsigned int)off, (int)v, (unsigned int)v);
          n++;
        }
      }
    }
  }
  if (IS_VALID_USER_PTR(g_profile.game_obj_ptr_addr)) {
    uint32_t go = *(volatile uint32_t *)(g_profile.game_obj_ptr_addr);
    probe_star_thresholds_region("game_obj", go, 0x900, 12);
    if (IS_VALID_USER_PTR(go) && go < PSP_USER_MEM_END - 0x700U) {
      int n = 0;
      for (uint32_t off = 0; off < 0x700U && n < 16; off += 4) {
        int32_t v = *(volatile int32_t *)(go + off);
        if (v >= 5000 && v <= 500000) {
          ud_log("  [GO_INT] game_obj+0x%03X = %d (0x%08X)", (unsigned int)off, (int)v, (unsigned int)v);
          n++;
        }
      }
    }
  }
  if (IS_VALID_USER_PTR(g_profile.gem_root_ptr_addr)) {
    uint32_t gr = *(volatile uint32_t *)(g_profile.gem_root_ptr_addr);
    probe_star_thresholds_region("gem_root", gr, 0x400, 8);
  }
  // Scan scoring/session BSS near 0x08B40000..0x08B80000 and 0x096E8000..0x096EC000
  probe_star_thresholds_region("bss_8b4", 0x08B40000U, 0x40000U, 10);
  probe_star_thresholds_region("mem_96e8", 0x096E8000U, 0x4000U, 10);
}

static void probe_song_start_state(const char *file_hint) {
  static int probe_count = 0;
  if (!g_config.debug_dump || probe_count >= 6) {
    return;
  }
  probe_count++;

  ud_log("=== PROBE_SONG_START #%d: last_file='%s' ===",
         probe_count, file_hint ? file_hint : "");
  probe_score_candidates("inject_custom");
}

static void probe_force_end_xrefs(void) {
  if (!g_config.debug_dump || !IS_VALID_USER_PTR(g_profile.force_end_flag_addr)) {
    return;
  }
  uint32_t target = g_profile.force_end_flag_addr;
  uint16_t lo = (uint16_t)(target & 0xFFFFU);
  uint16_t hi = (uint16_t)((target >> 16) + ((lo & 0x8000U) ? 1U : 0U));
  int found = 0;

  ud_log("=== PROBE_XREF force_end=0x%08X (hi=0x%04X lo=0x%04X) ===",
         (unsigned int)target, (unsigned int)hi, (unsigned int)lo);

  for (uint32_t pc = 0x08804000U; pc < 0x08B30000U && found < 12; pc += 4) {
    uint32_t ins = *(volatile uint32_t *)pc;
    // MIPS LUI: opcode 0x0F (0x3C000000), imm16 == hi
    if ((ins & 0xFFE0FFFFU) == (0x3C000000U | (uint32_t)hi)) {
      uint32_t rt = (ins >> 16) & 0x1FU;
      for (uint32_t d = 4; d <= 48; d += 4) {
        uint32_t ins2 = *(volatile uint32_t *)(pc + d);
        uint32_t op = (ins2 >> 26) & 0x3FU;
        uint32_t rs = (ins2 >> 21) & 0x1FU;
        uint16_t imm = (uint16_t)(ins2 & 0xFFFFU);
        // LW(0x23), SW(0x2B), LBU(0x24), SB(0x28), ADDIU(0x09)
        if (rs == rt && imm == lo &&
            (op == 0x23U || op == 0x2BU || op == 0x24U || op == 0x28U || op == 0x09U)) {
          ud_log("  [XREF] lui@0x%08X (0x%08X) -> op@0x%08X (0x%08X)",
                 (unsigned int)pc, (unsigned int)ins,
                 (unsigned int)(pc + d), (unsigned int)ins2);
          found++;
          break;
        }
      }
    }
  }
}

static void probe_song_info_diff(int orig_count) {
  if (!g_config.debug_dump || orig_count < 2 || orig_count > 256) {
    return;
  }
  uint32_t stride = (uint32_t)sizeof(SongInfo);
  uint32_t base_addr = g_profile.song_info_last_addr - (uint32_t)(orig_count - 1) * stride;
  if (!IS_VALID_USER_PTR(base_addr)) {
    return;
  }

  int idx_aqualung = -1;
  int idx_abc = -1;
  int idx_dlc = orig_count - 1;

  for (int i = 0; i < orig_count; i++) {
    SongInfo *si = (SongInfo *)(base_addr + (uint32_t)i * stride);
    if (IS_VALID_USER_PTR(si->internal_name_1)) {
      if (stricmp_fixed(si->internal_name_1, "aqualung", 16) == 0) idx_aqualung = i;
      if (stricmp_fixed(si->internal_name_1, "abc", 16) == 0) idx_abc = i;
    }
  }

  SongInfo *si_disc = (idx_aqualung >= 0)
                        ? (SongInfo *)(base_addr + (uint32_t)idx_aqualung * stride)
                        : (SongInfo *)(base_addr);
  SongInfo *si_dlc = (SongInfo *)(g_profile.song_info_last_addr);

  ud_log("=== PROBE_SONG_INFO base=0x%08X stride=0x%X count=%d (aqualung=%d abc=%d last=%d '%s') ===",
         (unsigned int)base_addr, (unsigned int)stride, orig_count,
         idx_aqualung, idx_abc, idx_dlc,
         IS_VALID_USER_PTR(si_dlc->internal_name_1) ? si_dlc->internal_name_1 : "?");

  // Also log +0x0C8 across ABC, Aqualung, ConstantMotion, and Last DLC to check if it's base_points
  for (int i = 0; i < orig_count; i++) {
    SongInfo *si = (SongInfo *)(base_addr + (uint32_t)i * stride);
    if (IS_VALID_USER_PTR(si->internal_name_1)) {
      if (stricmp_fixed(si->internal_name_1, "abc", 16) == 0 ||
          stricmp_fixed(si->internal_name_1, "aqualung", 16) == 0 ||
          stricmp_fixed(si->internal_name_1, "constantmotion", 16) == 0 ||
          i == idx_dlc) {
        uint32_t v0c8 = *(const uint32_t *)((const uint8_t *)si + 0x0C8);
        ud_log("  [SI_0C8] %s: +0x0C8=%u (0x%08X) +0x0BC=%u",
               si->internal_name_1, (unsigned int)v0c8, (unsigned int)v0c8,
               (unsigned int)(*(const uint32_t *)((const uint8_t *)si + 0x0BC)));
      }
    }
  }

  const uint32_t *wd = (const uint32_t *)si_disc;
  const uint32_t *wl = (const uint32_t *)si_dlc;
  uint32_t nwords = stride / 4U;
  for (uint32_t w = 0; w < nwords; w++) {
    if (wd[w] != wl[w]) {
      ud_log("  [SI_DIFF] +0x%03X: disc=0x%08X dlc=0x%08X",
             (unsigned int)(w * 4U), (unsigned int)wd[w], (unsigned int)wl[w]);
    }
  }
}

static void *ensure_custom_heap(size_t needed_bytes) {
  size_t max_cfg_bytes = (size_t)g_config.heap_size_kb * 1024U;
  if (max_cfg_bytes < 0x20000U) max_cfg_bytes = 0x20000U;
  if (needed_bytes < 0x20000U) needed_bytes = 0x20000U;
  if (needed_bytes > max_cfg_bytes) needed_bytes = max_cfg_bytes;

  // Align up to 4 KB
  needed_bytes = (needed_bytes + 0xFFFU) & ~0xFFFU;

  if (fixed_heap && fixed_heap_size >= needed_bytes) {
    return fixed_heap;
  }

  if (fixed_heap) {
    psp_free(fixed_heap);
    fixed_heap = NULL;
    fixed_heap_size = 0;
  }

  fixed_heap = psp_malloc(needed_bytes);
  if (fixed_heap) {
    fixed_heap_size = needed_bytes;
    ud_log("Allocated custom heap: %u KB @ 0x%08X",
           (unsigned int)(needed_bytes / 1024U), (unsigned int)fixed_heap);
    return fixed_heap;
  }

  // Fallback: try smaller allocation if user RAM is tight
  size_t fallback_bytes = (needed_bytes > 0x30000U) ? 0x30000U : 0x18000U;
  fixed_heap = psp_malloc(fallback_bytes);
  if (fixed_heap) {
    fixed_heap_size = fallback_bytes;
    ud_log("Allocated fallback custom heap: %u KB @ 0x%08X",
           (unsigned int)(fallback_bytes / 1024U), (unsigned int)fixed_heap);
    return fixed_heap;
  }

  ud_log("ERROR: Out of user RAM allocating custom heap (needed=%u KB, max_free=%u KB)",
         (unsigned int)(needed_bytes / 1024U),
         (unsigned int)(sceKernelMaxFreeMemSize() / 1024U));
  return NULL;
}

int inject_custom(int unk, int start_track) {
  (void)unk;

  // Step 1 diagnostic probe runs for BOTH disc songs and custom songs when debug_dump=1
  probe_song_start_state(last_file);

  char custom_name[MAX_CUSTOM_LEN];
  char custom_path[MAX_FILE_PATH_LEN];

  // The last file opened should be the custom .ATM file path at this point
  if (extract_custom_name(last_file, custom_name)) {
    return start_track;
  }

  CustomSong *custom = get_custom(&custom_man, custom_name);
  const CustomPaths *paths = get_custom_paths(&custom_man, custom_name);
  if (!custom || !paths) {
    return start_track;
  }

  if (build_custom_file_path(paths, paths->rbu_name, custom_path, sizeof(custom_path)) != 0) {
    ud_log("ERROR: Missing .RBU path for custom '%s'", custom_name);
    return start_track;
  }

  if (start_custom_load(custom_path) < 0) {
    return start_track;
  }

  // Dynamically ensure heap based on .rbu file size + overhead for gem_infos
  size_t rbu_size = get_custom_file_size();
  size_t needed = (rbu_size > 0) ? (rbu_size + 0x18000U) : ((size_t)g_config.heap_size_kb * 1024U);
  void *heap = ensure_custom_heap(needed);
  if (!heap) {
    end_custom_load();
    return start_track;
  }

  bump_alloc_init(&allocator, heap, fixed_heap_size - 8);

  if (load_tempo_map(&allocator, &g_profile) < 0 ||
      load_beat_map(&allocator, &g_profile) < 0 ||
      load_measure_map(&allocator, &g_profile) < 0) {
    ud_log("ERROR: Failed loading tempo/beat/measure maps for '%s'", custom_name);
    end_custom_load();
    return start_track;
  }

  uint32_t difficulty = 0;
  if (IS_VALID_USER_PTR(g_profile.difficulty_ptr_addr)) {
    uint32_t **diff_ptr = (uint32_t **)(g_profile.difficulty_ptr_addr);
    if (IS_VALID_USER_PTR(*diff_ptr)) {
      difficulty = **diff_ptr;
    }
  }
  if (difficulty > 3) {
    difficulty = 3;
  }

  if (set_load_difficulty(difficulty) < 0 ||
      load_gems(&allocator, &g_profile, difficulty) < 0 ||
      load_bars(&allocator, &g_profile) < 0) {
    ud_log("ERROR: Failed loading gems/bars for '%s' (diff=%u)", custom_name, (unsigned int)difficulty);
    end_custom_load();
    return start_track;
  }

  if (g_config.disable_solos) {
    clear_all_solos(&g_profile);
  } else {
    load_solos(&allocator, &g_profile);
  }

  load_screen_effects(&g_profile);

  if (g_config.patch_song_duration) {
    apply_custom_song_duration(&g_profile);
  }
  if (g_config.patch_star_thresholds) {
    apply_custom_star_thresholds(&g_profile);
  }
  end_custom_load();

  const int initial_track = custom->initial_track;
  if (IS_VALID_USER_PTR(g_profile.initial_track1_addr)) {
    _sw((uint32_t)initial_track, g_profile.initial_track1_addr);
  }
  if (IS_VALID_USER_PTR(g_profile.current_track_addr)) {
    _sw((uint32_t)initial_track, g_profile.current_track_addr);
  }

  ud_log("Injected custom '%s' (diff=%u, track=%d, heap_used=%u/%u B)",
         custom->display_name, (unsigned int)difficulty, initial_track,
         (unsigned int)allocator.offset, (unsigned int)allocator.size);
  log_last_chart_stats();

  return initial_track;
}

static int ends_with_ci(const char *str, const char *suffix) {
  if (!str || !suffix) return 0;
  size_t slen = strlen(str);
  size_t xlen = strlen(suffix);
  if (xlen > slen) return 0;
  return stricmp_fixed(str + slen - xlen, suffix, xlen) == 0;
}

static int file_exists_stat(const char *path) {
  SceIoStat st;
  return (path && path[0] != '\0' && sceIoGetstat(path, &st) >= 0) ? 1 : 0;
}

/*
 * nploader_mod / ARK NoDRM does not provide patches to this user module,
 * so calling sceIoOpenAsync/sceIoOpen/sceIoGetstat directly won't decrypt DLC.
 * Instead we call the game's own IoFileMgrForUser import stubs saved at hook install time.
 */
static int (*npdrm_sceIoOpenAsync)(const char *filename, int flags, int mode) = NULL;
static int (*orig_sceIoOpen)(const char *filename, int flags, int mode) = NULL;
static int (*orig_sceIoGetstat)(const char *filename, SceIoStat *stat) = NULL;
static int (*orig_sceIoDopen)(const char *dirname) = NULL;
static int (*orig_sceIoIoctl)(SceUID fd, unsigned int cmd, void *indata, int inlen, void *outdata, int outlen) = NULL;
static int (*orig_sceIoIoctlAsync)(SceUID fd, unsigned int cmd, void *indata, int inlen, void *outdata, int outlen) = NULL;
static int (*orig_sceNpDrmEdataSetupKey)(SceUID fd) = NULL;
static SceOff (*orig_sceNpDrmEdataGetDataSize)(SceUID fd) = NULL;
static int (*orig_sceNpDrmOpen)(const char *path, int flags, SceMode mode, int type, void *buf, int unk) = NULL;
static SceUID g_plain_bm_fd = -1;
static SceOff g_plain_bm_size = 0;

static const char *resolve_custom_io_path(const char *filename, char *buf, size_t buf_size,
                                          int log_tag, int *out_is_custom, int *out_strip_npdrm) {
  if (out_is_custom) *out_is_custom = 0;
  if (out_strip_npdrm) *out_strip_npdrm = 0;
  if (!filename || !buf || buf_size == 0) {
    return filename;
  }

  char path_copy[MAX_FILE_PATH_LEN];
  strncpy(path_copy, filename, sizeof(path_copy) - 1);
  path_copy[sizeof(path_copy) - 1] = '\0';

  char custom_name[MAX_CUSTOM_LEN];
  if (extract_custom_name(path_copy, custom_name) != 0) {
    return filename;
  }

  const CustomPaths *paths = get_custom_paths(&custom_man, custom_name);
  if (!paths) {
    return filename;
  }

  if (out_is_custom) *out_is_custom = 1;

  if (ends_with_ci(filename, ".ATM")) {
    if (build_custom_file_path(paths, paths->atm_name, buf, buf_size) == 0) {
      if (log_tag) {
        ud_log("VFS[%s] ATM (%s) -> %s",
               log_tag == 1 ? "openAsync" : (log_tag == 2 ? "open" : "stat"),
               custom_name, buf);
      }
      return buf;
    }
  } else if (ends_with_ci(filename, "BEATMATCH.STR.EDAT") ||
             ends_with_ci(filename, "BEATMATCH.STR")) {
    if (!g_using_disc_template && paths->has_local_beatmatch && file_exists_stat(filename)) {
      return filename;
    }
    const char *target = (!g_using_disc_template && custom_man.shared_beatmatch_path[0] != '\0')
                           ? custom_man.shared_beatmatch_path
                           : DISC_TEMPLATE_BEATMATCH;
    if (out_strip_npdrm && ends_with_ci(filename, ".EDAT") && !ends_with_ci(target, ".EDAT")) {
      *out_strip_npdrm = 1;
    }
    if (log_tag) {
      ud_log("VFS[%s] BEATMATCH (%s) -> %s%s",
             log_tag == 1 ? "openAsync" : (log_tag == 2 ? "open" : "stat"),
             custom_name, target,
             (out_strip_npdrm && *out_strip_npdrm) ? " [plain]" : "");
    }
    return target;
  } else if (ends_with_ci(filename, "_PREVIEW.AT3")) {
    const char *target = NULL;
    if (paths->preview_name[0] != '\0' &&
        build_custom_file_path(paths, paths->preview_name, buf, buf_size) == 0) {
      target = buf;
    } else if (!g_using_disc_template && custom_man.shared_preview_path[0] != '\0') {
      target = custom_man.shared_preview_path;
    } else {
      target = DISC_TEMPLATE_PREVIEW;
    }
    if (out_strip_npdrm && !ends_with_ci(target, ".EDAT")) {
      *out_strip_npdrm = 1;
    }
    if (log_tag == 1 || (log_tag && g_config.debug_dump)) {
      ud_log("VFS[%s] PREVIEW (%s) -> %s",
             log_tag == 1 ? "openAsync" : (log_tag == 2 ? "open" : "stat"),
             custom_name, target);
    }
    return target;
  } else if (log_tag) {
    ud_log("VFS[%s] OTHER (%s) -> %s",
           log_tag == 1 ? "openAsync" : (log_tag == 2 ? "open" : "stat"),
           custom_name, filename);
  }

  return filename;
}

static int snoop_open_async(const char *filename, int flags, int mode) {
  static char last_logged_music[MAX_FILE_PATH_LEN];
  static int music_open_logs = 0;
  char redirect_buf[MAX_FILE_PATH_LEN];
  const char *open_path = filename;
  int strip_npdrm = 0;

  if (filename) {
    int is_custom = 0;
    open_path = resolve_custom_io_path(filename, redirect_buf, sizeof(redirect_buf), 1, &is_custom, &strip_npdrm);
    if (strip_npdrm && (flags & 0x40000000)) {
      ud_log("  [0-DLC] openAsync flags=0x%08X -> 0x%08X (plain disc0)",
             (unsigned int)flags, (unsigned int)(flags & ~0x40000000));
      flags &= ~0x40000000;
    }

    int is_music = (strstr(filename, "/MUSIC/") != NULL || strstr(filename, "/music/") != NULL);
    if (is_music) {
      if (ends_with_ci(filename, "BEATMATCH.STR.EDAT") || ends_with_ci(filename, "BEATMATCH.STR")) {
        // Record active song only when BEATMATCH loads
        strncpy(last_file, filename, MAX_FILE_PATH_LEN - 1);
        last_file[MAX_FILE_PATH_LEN - 1] = '\0';
      } else if (ends_with_ci(filename, "_PREVIEW.AT3") || ends_with_ci(filename, ".ATM") ||
                 ends_with_ci(filename, ".STR.EDAT") || ends_with_ci(filename, ".STR")) {
        // Clear latched BEATMATCH once its .ATM opens (after h_game_init) or when returning
        // to menu previews / jukebox tracks so stock disc/menu songs never inherit a custom chart.
        last_file[0] = '\0';
      }
    }

    if (g_config.debug_dump && is_music && music_open_logs < 25 && strcmp(filename, last_logged_music) != 0) {
      strncpy(last_logged_music, filename, sizeof(last_logged_music) - 1);
      last_logged_music[sizeof(last_logged_music) - 1] = '\0';
      music_open_logs++;
      ud_log("  [IO_ASYNC #%d] flags=0x%08X %s -> %s",
             music_open_logs, (unsigned int)flags, filename, open_path);
    }
  }
  int ret = npdrm_sceIoOpenAsync(open_path, flags, mode);
  if (strip_npdrm && ret >= 0 && open_path && ends_with_ci(open_path, "BEATMATCH.STR")) {
    g_plain_bm_fd = ret;
    if (g_plain_bm_size <= 0) {
      SceIoStat st;
      if (sceIoGetstat(open_path, &st) >= 0) {
        g_plain_bm_size = st.st_size;
      }
    }
  }
  return ret;
}

static int h_sceIoOpen(const char *filename, int flags, int mode) {
  char redirect_buf[MAX_FILE_PATH_LEN];
  const char *open_path = filename;
  int strip_npdrm = 0;
  if (filename) {
    int is_custom = 0;
    open_path = resolve_custom_io_path(filename, redirect_buf, sizeof(redirect_buf), 2, &is_custom, &strip_npdrm);
    if (strip_npdrm && (flags & 0x40000000)) {
      ud_log("  [0-DLC] open flags=0x%08X -> 0x%08X (plain disc0)",
             (unsigned int)flags, (unsigned int)(flags & ~0x40000000));
      flags &= ~0x40000000;
    }
    if (is_custom && (ends_with_ci(filename, "BEATMATCH.STR.EDAT") ||
                      ends_with_ci(filename, "BEATMATCH.STR"))) {
      strncpy(last_file, filename, MAX_FILE_PATH_LEN - 1);
      last_file[MAX_FILE_PATH_LEN - 1] = '\0';
    }
  }
  int ret = orig_sceIoOpen(open_path, flags, mode);
  if (strip_npdrm && ret >= 0 && open_path && ends_with_ci(open_path, "BEATMATCH.STR")) {
    g_plain_bm_fd = ret;
  }
  return ret;
}

static int h_sceIoGetstat(const char *filename, SceIoStat *stat) {
  char redirect_buf[MAX_FILE_PATH_LEN];
  const char *stat_path = filename;
  if (filename) {
    stat_path = resolve_custom_io_path(filename, redirect_buf, sizeof(redirect_buf), 3, NULL, NULL);
    if (g_using_disc_template && stat_path == filename &&
        (ends_with_ci(filename, "/MUSIC") || ends_with_ci(filename, "/MUSIC/"))) {
      stat_path = (custom_man.custom_count > 0) ? custom_man.paths[0].folder_dir : g_plugin_dir;
    }
  }
  return orig_sceIoGetstat(stat_path, stat);
}

static int h_sceIoDopen(const char *dirname) {
  const char *target = dirname;
  if (dirname && ends_with_ci(dirname, "PREVIEW_CACHE")) {
    // Returning to menu/song-select: clear any latched custom BEATMATCH path
    last_file[0] = '\0';
    g_plain_bm_fd = -1;
  }
  if (g_using_disc_template && g_customs_injected && dirname &&
      (ends_with_ci(dirname, "/MUSIC") || ends_with_ci(dirname, "/MUSIC/"))) {
    target = (custom_man.custom_count > 0) ? custom_man.paths[0].folder_dir : g_plugin_dir;
  }
  return orig_sceIoDopen(target);
}

static int h_sceIoIoctl(SceUID fd, unsigned int cmd, void *indata, int inlen, void *outdata, int outlen) {
  if (g_plain_bm_fd >= 0 && fd == g_plain_bm_fd &&
      (cmd == 0x04100001U || cmd == 0x04100002U)) {
    ud_log("  [0-DLC] ioctl(fd=%d, cmd=0x%08X) -> bypassed (0)", (int)fd, cmd);
    return 0;
  }
  int ret = orig_sceIoIoctl(fd, cmd, indata, inlen, outdata, outlen);
  if (g_plain_bm_fd >= 0 && fd == g_plain_bm_fd) {
    ud_log("  [0-DLC] ioctl(fd=%d, cmd=0x%08X) ret=0x%08X", (int)fd, cmd, (unsigned int)ret);
  }
  return ret;
}

static int h_sceIoIoctlAsync(SceUID fd, unsigned int cmd, void *indata, int inlen, void *outdata, int outlen) {
  int ret = orig_sceIoIoctlAsync(fd, cmd, indata, inlen, outdata, outlen);
  if (g_plain_bm_fd >= 0 && fd == g_plain_bm_fd) {
    ud_log("  [0-DLC] ioctlAsync(fd=%d, cmd=0x%08X) ret=0x%08X", (int)fd, cmd, (unsigned int)ret);
  }
  return ret;
}

static int h_sceNpDrmEdataSetupKey(SceUID fd) {
  if (g_plain_bm_fd >= 0 && fd == g_plain_bm_fd) {
    ud_log("  [0-DLC] sceNpDrmEdataSetupKey(fd=%d) -> bypassed (0, plain disc0)", (int)fd);
    return 0;
  }
  int ret = orig_sceNpDrmEdataSetupKey(fd);
  ud_log("  [NPDRM] EdataSetupKey(fd=%d) ret=0x%08X", (int)fd, (unsigned int)ret);
  return ret;
}

static SceOff h_sceNpDrmEdataGetDataSize(SceUID fd) {
  if (g_plain_bm_fd >= 0 && fd == g_plain_bm_fd && g_plain_bm_size > 0) {
    ud_log("  [0-DLC] sceNpDrmEdataGetDataSize(fd=%d) -> %u B (plain disc0)",
           (int)fd, (unsigned int)g_plain_bm_size);
    return g_plain_bm_size;
  }
  return orig_sceNpDrmEdataGetDataSize(fd);
}

static int h_sceNpDrmOpen(const char *path, int flags, SceMode mode, int type, void *buf, int unk) {
  ud_log("  [NPDRM] sceNpDrmOpen('%s', flags=0x%08X)", path ? path : "(null)", (unsigned int)flags);
  return orig_sceNpDrmOpen(path, flags, mode, type, buf, unk);
}

typedef struct {
  const char *libname;
  uint16_t version;
  uint16_t attribute;
  uint8_t  len;
  uint8_t  vstubcount;
  uint16_t stubcount;
  uint32_t *nidtable;
  uint32_t stubtable;
} PSPStubTable;

static void install_io_vfs_hooks(uint32_t stub_open_async) {
  uint32_t stub_open = 0;
  uint32_t stub_getstat = 0;
  uint32_t stub_dopen = 0;
  uint32_t stub_ioctl = 0;
  uint32_t stub_ioctl_async = 0;
  uint32_t stub_npdrm_setup = 0;
  uint32_t stub_npdrm_size = 0;
  uint32_t stub_npdrm_open = 0;

  // Locate the game's IoFileMgrForUser and scePspNpDrm_user stub tables
  for (uint32_t addr = 0x08AE0000U; addr < 0x08B60000U; addr += 4) {
    const PSPStubTable *t = (const PSPStubTable *)addr;
    if (!IS_VALID_USER_PTR((uint32_t)t->libname) ||
        !IS_VALID_USER_PTR((uint32_t)t->nidtable) ||
        !IS_VALID_USER_PTR(t->stubtable)) {
      continue;
    }
    if (t->len < 5 || t->len > 8 || t->stubcount == 0 || t->stubcount > 64) {
      continue;
    }
    if (strcmp(t->libname, "IoFileMgrForUser") == 0) {
      int verified = 0;
      uint32_t found_open = 0, found_getstat = 0, found_dopen = 0, found_ioctl = 0, found_ioctla = 0;
      for (uint16_t k = 0; k < t->stubcount; k++) {
        uint32_t nid = t->nidtable[k];
        uint32_t stub_addr = t->stubtable + (uint32_t)k * 8U;
        if (nid == 0x89AA9906U && stub_addr == stub_open_async) {
          verified = 1;
        } else if (nid == 0x109F50BCU) {
          found_open = stub_addr;
        } else if (nid == 0xACE946E8U) {
          found_getstat = stub_addr;
        } else if (nid == 0xB29DDF9CU) {
          found_dopen = stub_addr;
        } else if (nid == 0x63632449U) {
          found_ioctl = stub_addr;
        } else if (nid == 0xE95A012BU) {
          found_ioctla = stub_addr;
        }
      }
      if (verified) {
        stub_open = found_open;
        stub_getstat = found_getstat;
        stub_dopen = found_dopen;
        stub_ioctl = found_ioctl;
        stub_ioctl_async = found_ioctla;
      }
    } else if (strcmp(t->libname, "scePspNpDrm_user") == 0 ||
               strcmp(t->libname, "sceNpDrm") == 0) {
      for (uint16_t k = 0; k < t->stubcount; k++) {
        uint32_t nid = t->nidtable[k];
        uint32_t stub_addr = t->stubtable + (uint32_t)k * 8U;
        if (nid == 0x08D98894U) {
          stub_npdrm_setup = stub_addr;
        } else if (nid == 0x219EF5CCU) {
          stub_npdrm_size = stub_addr;
        } else if (nid == 0x275987D1U) {
          stub_npdrm_open = stub_addr;
        }
      }
    }
  }

  uint32_t jal_oa = MAKE_CALL(stub_open_async);
  uint32_t jal_o  = stub_open ? MAKE_CALL(stub_open) : 0;
  uint32_t jal_gs = stub_getstat ? MAKE_CALL(stub_getstat) : 0;
  uint32_t jal_do = stub_dopen ? MAKE_CALL(stub_dopen) : 0;
  uint32_t jal_io = stub_ioctl ? MAKE_CALL(stub_ioctl) : 0;
  uint32_t jal_ia = stub_ioctl_async ? MAKE_CALL(stub_ioctl_async) : 0;
  uint32_t jal_ns = stub_npdrm_setup ? MAKE_CALL(stub_npdrm_setup) : 0;
  uint32_t jal_nz = stub_npdrm_size ? MAKE_CALL(stub_npdrm_size) : 0;
  uint32_t jal_no = stub_npdrm_open ? MAKE_CALL(stub_npdrm_open) : 0;

  if (stub_open)        orig_sceIoOpen = (int (*)(const char *, int, int))stub_open;
  if (stub_getstat)     orig_sceIoGetstat = (int (*)(const char *, SceIoStat *))stub_getstat;
  if (stub_dopen)       orig_sceIoDopen = (int (*)(const char *))stub_dopen;
  if (stub_ioctl)       orig_sceIoIoctl = (int (*)(SceUID, unsigned int, void *, int, void *, int))stub_ioctl;
  if (stub_ioctl_async) orig_sceIoIoctlAsync = (int (*)(SceUID, unsigned int, void *, int, void *, int))stub_ioctl_async;
  if (stub_npdrm_setup) orig_sceNpDrmEdataSetupKey = (int (*)(SceUID))stub_npdrm_setup;
  if (stub_npdrm_size)  orig_sceNpDrmEdataGetDataSize = (SceOff (*)(SceUID))stub_npdrm_size;
  if (stub_npdrm_open)  orig_sceNpDrmOpen = (int (*)(const char *, int, SceMode, int, void *, int))stub_npdrm_open;

  int cnt_oa = 0, cnt_o = 0, cnt_gs = 0, cnt_do = 0, cnt_io = 0, cnt_ia = 0, cnt_ns = 0, cnt_nz = 0, cnt_no = 0;
  uint32_t scan_end = (stub_open_async > 0x08804000U && stub_open_async < 0x08B50000U)
                        ? (stub_open_async & ~0xFFFU)
                        : 0x08B30000U;

  for (uint32_t pc = 0x08804000U; pc < scan_end; pc += 4) {
    uint32_t ins = *(volatile uint32_t *)pc;
    if (ins == jal_oa) {
      _sw(MAKE_CALL(&snoop_open_async), pc);
      cnt_oa++;
    } else if (jal_o && ins == jal_o) {
      _sw(MAKE_CALL(&h_sceIoOpen), pc);
      cnt_o++;
    } else if (jal_gs && ins == jal_gs) {
      _sw(MAKE_CALL(&h_sceIoGetstat), pc);
      cnt_gs++;
    } else if (jal_do && ins == jal_do) {
      _sw(MAKE_CALL(&h_sceIoDopen), pc);
      cnt_do++;
    } else if (jal_io && ins == jal_io) {
      _sw(MAKE_CALL(&h_sceIoIoctl), pc);
      cnt_io++;
    } else if (jal_ia && ins == jal_ia) {
      _sw(MAKE_CALL(&h_sceIoIoctlAsync), pc);
      cnt_ia++;
    } else if (jal_ns && ins == jal_ns) {
      _sw(MAKE_CALL(&h_sceNpDrmEdataSetupKey), pc);
      cnt_ns++;
    } else if (jal_nz && ins == jal_nz) {
      _sw(MAKE_CALL(&h_sceNpDrmEdataGetDataSize), pc);
      cnt_nz++;
    } else if (jal_no && ins == jal_no) {
      _sw(MAKE_CALL(&h_sceNpDrmOpen), pc);
      cnt_no++;
    }
  }

  ud_log("VFS hooks: openAsync=%d open=%d stat=%d dopen=%d ioctl=%d ioctlA=%d npdrm(setup=%d,size=%d,open=%d)",
         cnt_oa, cnt_o, cnt_gs, cnt_do, cnt_io, cnt_ia, cnt_ns, cnt_nz, cnt_no);
}

static int is_printable_cstr(uint32_t addr, int max_check) {
  if (!IS_VALID_USER_PTR(addr)) return 0;
  const unsigned char *s = (const unsigned char *)addr;
  int len = 0;
  while (len < max_check && s[len] != '\0') {
    unsigned char c = s[len];
    if (c < 0x20 && c != '\n' && c != '\r' && c != '\t') return 0;
    len++;
  }
  return (len > 0 && len < max_check);
}

static int looks_like_music_dict_table(uint32_t table_ptr) {
  if (!IS_VALID_USER_PTR(table_ptr) ||
      table_ptr > (PSP_USER_MEM_END - 32U) ||
      (table_ptr & 3U) != 0) {
    return 0;
  }
  uint32_t *entries = (uint32_t *)table_ptr;
  for (int k = 0; k <= 4; k++) {
    uint32_t p0 = entries[k];
    uint32_t p1 = entries[k + 1];
    if (!IS_VALID_USER_PTR(p0) || !IS_VALID_USER_PTR(p1)) {
      continue;
    }
    const char *s0 = (const char *)p0;
    const char *s1 = (const char *)p1;
    // All 5 languages (EN/FR/GE/IT/SP) keep "3's & 7's" followed by "Queens of the Stone Age"
    if (strncmp(s0, "3's & 7's", 9) == 0 &&
        strncmp(s1, "Queens of the Stone Age", 23) == 0) {
      return 1;
    }
    // Secondary check: language header string followed by valid printable song strings
    if ((strncmp(s0, "Spanish", 7) == 0 ||
         strncmp(s0, "French", 6) == 0 ||
         strncmp(s0, "German", 6) == 0 ||
         strncmp(s0, "Italian", 7) == 0 ||
         strncmp(s0, "English", 7) == 0) &&
        is_printable_cstr(p1, 64) &&
        is_printable_cstr(entries[k + 2], 64)) {
      return 1;
    }
  }
  return 0;
}

static uint32_t scan_dict_slot_range(uint32_t start_addr, uint32_t end_addr, uint32_t skip_addr) {
  if (start_addr < PSP_USER_MEM_START) start_addr = PSP_USER_MEM_START;
  if (end_addr > PSP_USER_MEM_END - 4) end_addr = PSP_USER_MEM_END - 4;
  start_addr &= ~3U;

  for (uint32_t addr = start_addr; addr <= end_addr; addr += 4) {
    if (addr == skip_addr) continue;
    uint32_t ptr = *(volatile uint32_t *)addr;
    if (looks_like_music_dict_table(ptr)) {
      return addr;
    }
  }
  return 0;
}

static uint32_t resolve_active_dict_slot(void) {
  // Fast path: default English slot is valid
  if (IS_VALID_USER_PTR(g_profile.dict_addr)) {
    uint32_t def_ptr = *(volatile uint32_t *)(g_profile.dict_addr);
    if (IS_VALID_USER_PTR(def_ptr)) {
      return g_profile.dict_addr;
    }
  }

  // Non-English language active (e.g., Spanish/French/German/Italian):
  // scan nearby dictionary table slots first, then widen if needed.
  uint32_t slot = scan_dict_slot_range(
      g_profile.dict_addr - 0x80U, g_profile.dict_addr + 0x100U, g_profile.dict_count_addr);
  if (slot) return slot;

  slot = scan_dict_slot_range(
      g_profile.dict_addr - 0x1000U, g_profile.dict_addr + 0x1000U, g_profile.dict_count_addr);
  if (slot) return slot;

  slot = scan_dict_slot_range(0x08B50000U, 0x08B70000U, g_profile.dict_count_addr);
  return slot;
}

static const SongInfo *select_song_info_template(int orig_count) {
  static int logged = 0;
  uint32_t stride = (uint32_t)sizeof(SongInfo);
  uint32_t base_addr = g_profile.song_info_last_addr - 111U * stride;

  const SongInfo *dlc_tmpl = NULL;
  const SongInfo *disc_tmpl = NULL;

  if (orig_count >= 2 && orig_count <= 256 && IS_VALID_USER_PTR(base_addr)) {
    for (int i = 0; i < orig_count; i++) {
      const SongInfo *si = (const SongInfo *)(base_addr + (uint32_t)i * stride);
      uint32_t flags = *(const uint32_t *)((const uint8_t *)si + 0x020);
      uint32_t dlc_ptr = *(const uint32_t *)((const uint8_t *)si + 0x108);

      if ((flags & 0x0080U) != 0U) {
        // Baked-in DLC SongInfo entry
        if (!dlc_tmpl || IS_VALID_USER_PTR(dlc_ptr)) {
          dlc_tmpl = si;
        }
      } else {
        if (!disc_tmpl ||
            (IS_VALID_USER_PTR(si->internal_name_1) &&
             stricmp_fixed(si->internal_name_1, "aqualung", 16) == 0)) {
          disc_tmpl = si;
        }
      }
    }
  }

  const SongInfo *chosen = dlc_tmpl
                             ? dlc_tmpl
                             : (disc_tmpl ? disc_tmpl : (const SongInfo *)(g_profile.song_info_last_addr));

  if (g_config.template_mode == 2 && custom_man.shared_beatmatch_path[0] != '\0') {
    // Legacy DLC mode: redirect BEATMATCH.STR.EDAT to an installed DLC on MS0
    g_using_disc_template = 0;
  } else {
    // Default (0 = auto) and 1 = 0-DLC mode: redirect BEATMATCH.STR.EDAT to the unencrypted
    // disc0:/PSP_GAME/USRDIR/MUSIC/AQUALUNG/BEATMATCH.STR (0 official DLCs & 0 NoDRM needed!)
    g_using_disc_template = 1;
  }

  if (!logged) {
    logged = 1;
    ud_log("SongInfo template: '%s' (mode=%s)",
           IS_VALID_USER_PTR(chosen->internal_name_1) ? chosen->internal_name_1 : "?",
           g_using_disc_template ? "0-DLC disc0 BEATMATCH" : "virtual MS0 DLC");
  }
  return chosen;
}

static int inject_custom_songs_into_tables(const char *trigger);

static int (*orig_load_songs)(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t t0) = NULL;
static int h_load_disc_songs_1(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t t0) {
  int ret = orig_load_songs(a0, a1, a2, a3, t0);
  inject_custom_songs_into_tables("0-DLC sync @08A2E6E8");
  return ret;
}

static int inject_custom_songs_into_tables(const char *trigger) {
  static uint32_t active_dict_slot = 0;
  static int dict_logged = 0;
  static int dict_warned = 0;

  const uint32_t custom_count = custom_man.custom_count;
  if (custom_count == 0) {
    return 0;
  }

  // Resolve SongManager dynamically from 0x08C0B65C (fallback to static profile addresses)
  uint32_t song_mgr = *(volatile uint32_t *)0x08C0B65CU;
  uint32_t sc1_addr = g_profile.song_count1_addr;
  uint32_t sc2_addr = g_profile.song_count2_addr;
  uint32_t table_base = g_profile.song_info_last_addr - 111U * (uint32_t)sizeof(SongInfo);
  if (IS_VALID_USER_PTR(song_mgr)) {
    sc2_addr = song_mgr;
    sc1_addr = song_mgr + 0x30U;
    table_base = song_mgr + 0x20U;
  }

  int cur_sc = (int)_lw(sc1_addr);
  int cur_dc = (int)_lw(g_profile.dict_count_addr);
  if (cur_sc <= 0 || cur_sc > 256 || cur_dc <= 100 || cur_dc > 4096) {
    return 0;
  }

  // Fast path: already injected for the current table state (verify_files is called in a loop!)
  if (g_customs_injected &&
      (uint32_t)cur_sc == (uint32_t)g_orig_song_count + custom_count + 1U) {
    return 1;
  }

  // Capture (or re-capture if the game rebuilt its SongManager table) original counts
  g_orig_song_count = cur_sc;
  g_orig_text_count = cur_dc;
  uint8_t dlc_flag = *(volatile uint8_t *)0x08B83281U;
  ud_log("inject_song_list (%s): mgr=0x%08X sc1=%d sc2=%d orig_dict=%d customs=%u dlc_flag=%u (free=%u KB)",
         trigger ? trigger : "?",
         (unsigned int)song_mgr,
         g_orig_song_count, (int)_lw(sc2_addr), g_orig_text_count, (unsigned int)custom_count,
         (unsigned int)dlc_flag,
         (unsigned int)(sceKernelMaxFreeMemSize() / 1024U));

  if (g_config.debug_dump) {
    ud_log_hex_words("DICT_AREA", g_profile.dict_addr - 0x10, 48);
    probe_song_info_diff(g_orig_song_count);
  }

  // Re-validate cached slot or resolve active dictionary (supports EN/FR/GE/IT/SP)
  if (!IS_VALID_USER_PTR(active_dict_slot) ||
      !IS_VALID_USER_PTR(*(volatile uint32_t *)active_dict_slot)) {
    active_dict_slot = resolve_active_dict_slot();
  }

  if (!IS_VALID_USER_PTR(active_dict_slot) ||
      !IS_VALID_USER_PTR(*(volatile uint32_t *)active_dict_slot)) {
    if (!dict_warned) {
      dict_warned = 1;
      ud_log("WARNING: Could not locate active dictionary pointer near 0x%08X (default=0x%08X); skipping custom injection",
             (unsigned int)g_profile.dict_addr,
             IS_VALID_USER_PTR(g_profile.dict_addr)
                 ? (unsigned int)(*(volatile uint32_t *)(g_profile.dict_addr))
                 : 0U);
      ud_log_hex_words("DICT_AREA", g_profile.dict_addr - 0x10, 48);
    }
    return 0;
  }

  uint8_t ***dictionary = (uint8_t ***)(active_dict_slot);
  if (!dict_logged) {
    dict_logged = 1;
    uint32_t table_ptr = (uint32_t)(*dictionary);
    uint32_t *e = (uint32_t *)table_ptr;
    const char *s0 = is_printable_cstr(e[0], 48) ? (const char *)e[0] : "?";
    const char *s1 = is_printable_cstr(e[1], 48) ? (const char *)e[1] : "?";
    ud_log("Active dictionary resolved @ 0x%08X -> 0x%08X (s0='%s', s1='%s')",
           (unsigned int)active_dict_slot, (unsigned int)table_ptr, s0, s1);
  }

  // Relocate ALL THREE parallel dictionary tables (d1 @ slot+0x00, d2 @ slot+0x30,
  // d3 @ slot+0x60) to dedicated zero-initialized buffers. Without relocating d2 & d3,
  // custom dictionary indices (e.g. 363 in 0-DLC mode or 535 with 2+ customs) read past
  // the end of d2/d3 directly into dlmalloc's next-chunk header (0x5B1 / 0x165E1) and
  // dereference it as a pointer, causing an instant PSP freeze/shutdown in Quickplay!
  uint8_t **dict_table = *dictionary;
  if (g_orig_text_count > 0 && g_orig_text_count <= 4096) {
    uint32_t needed_entries = (uint32_t)g_orig_text_count + custom_count * 2U + 16U;
    if (!g_safe_dict_table || g_safe_dict_cap < needed_entries) {
      if (g_safe_dict_table) { psp_free(g_safe_dict_table); g_safe_dict_table = NULL; }
      if (g_safe_dict_aux2)  { psp_free(g_safe_dict_aux2);  g_safe_dict_aux2  = NULL; }
      if (g_safe_dict_aux3)  { psp_free(g_safe_dict_aux3);  g_safe_dict_aux3  = NULL; }
      g_safe_dict_cap = 0;

      g_safe_dict_table = (uint8_t **)psp_malloc(needed_entries * sizeof(uint8_t *));
      g_safe_dict_aux2  = (uint32_t *)psp_malloc(needed_entries * sizeof(uint32_t));
      g_safe_dict_aux3  = (uint32_t *)psp_malloc(needed_entries * sizeof(uint32_t));
      if (g_safe_dict_table) {
        g_safe_dict_cap = needed_entries;
        ud_log("Allocated safe dictionary tables (d1/d2/d3): %u entries @ 0x%08X / 0x%08X / 0x%08X",
               (unsigned int)needed_entries,
               (unsigned int)g_safe_dict_table,
               (unsigned int)g_safe_dict_aux2,
               (unsigned int)g_safe_dict_aux3);
      }
    }
    if (g_safe_dict_table && dict_table != g_safe_dict_table) {
      memset(g_safe_dict_table, 0, needed_entries * sizeof(uint8_t *));
      memcpy(g_safe_dict_table, dict_table, (size_t)g_orig_text_count * sizeof(uint8_t *));
      *dictionary = g_safe_dict_table;
      dict_table = g_safe_dict_table;
    }
    uint32_t **slot_d2 = (uint32_t **)(active_dict_slot + 0x30U);
    if (g_safe_dict_aux2 && IS_VALID_USER_PTR((uint32_t)(*slot_d2)) && *slot_d2 != g_safe_dict_aux2) {
      memset(g_safe_dict_aux2, 0, needed_entries * sizeof(uint32_t));
      memcpy(g_safe_dict_aux2, *slot_d2, (size_t)g_orig_text_count * sizeof(uint32_t));
      *slot_d2 = g_safe_dict_aux2;
    }
    uint32_t **slot_d3 = (uint32_t **)(active_dict_slot + 0x60U);
    if (g_safe_dict_aux3 && IS_VALID_USER_PTR((uint32_t)(*slot_d3)) && *slot_d3 != g_safe_dict_aux3) {
      memset(g_safe_dict_aux3, 0, needed_entries * sizeof(uint32_t));
      memcpy(g_safe_dict_aux3, *slot_d3, (size_t)g_orig_text_count * sizeof(uint32_t));
      *slot_d3 = g_safe_dict_aux3;
    }
  }

  // If 0 official DLCs exist in MUSIC/, ensure the engine's DLC-enabled byte (0x08B83281) is 1
  if (*(volatile uint8_t *)0x08B83281U == 0U) {
    *(volatile uint8_t *)0x08B83281U = 1U;
    ud_log("Enabled engine DLC visibility flag @ 0x08B83281 (0 -> 1) for 0-DLC mode");
  }

  const SongInfo *tmpl = select_song_info_template(g_orig_song_count);
  uint32_t stride = (uint32_t)sizeof(SongInfo);

  // Compute diff/era/genre dictionary offsets dynamically from Aqualung (always in SongInfo[0..54])!
  // Static offsets (0x167/0x16E/0x173) only match when all official DLCs are loaded (orig_dict=533);
  // in 0-DLC mode (orig_dict=362) those static indices point PAST the end of the dictionary!
  uint32_t diff_off  = g_profile.diff_offset;
  uint32_t era_off   = g_profile.era_offset;
  uint32_t genre_off = g_profile.genre_offset;
  for (int k = 0; k < g_orig_song_count && k < 64; k++) {
    const SongInfo *si = (const SongInfo *)(table_base + (uint32_t)k * stride);
    if (IS_VALID_USER_PTR(si->internal_name_1) &&
        stricmp_fixed(si->internal_name_1, "aqualung", 16) == 0) {
      // Aqualung is always difficulty=2, era=1 (1970s), genre=14 (Prog)
      if (si->difficulty_id >= 2 && si->era_id >= 1 && si->genre_id >= 14) {
        diff_off  = (uint32_t)(si->difficulty_id - 2);
        era_off   = (uint32_t)(si->era_id - 1);
        genre_off = (uint32_t)(si->genre_id - 14);
        ud_log("Dynamic dict offsets from Aqualung: diff=0x%X era=0x%X genre=0x%X (orig_dict=%d)",
               (unsigned int)diff_off, (unsigned int)era_off, (unsigned int)genre_off, g_orig_text_count);
      }
      break;
    }
  }

  SongInfo *song_info = (SongInfo *)(table_base + (uint32_t)(g_orig_song_count - 1) * stride);

  for (uint32_t i = 0; i < custom_count; i++) {
    // Copy selected SongInfo template into next slot
    song_info += 1;
    memcpy(song_info, tmpl, sizeof(SongInfo));

    // Ensure exact playable & verified DLC fields:
    //   0x018C = standard DLC flags (0x0004 | 0x0008 | 0x0080 IS_DLC | 0x0100)
    //   0x0040 = DLC_VERIFIED_OK (normally OR'd in by verify_files @ 0x089F1B08 on success;
    //            in true 0-DLC mode verify_files is skipped, so setting bit 6 here makes
    //            Quickplay's filter_fn include custom songs immediately without MUSIC/!)
    uint8_t *raw = (uint8_t *)song_info;
    uint32_t old_f = *(uint32_t *)(raw + 0x020);
    if ((old_f & 0x0080U) == 0U) {
      *(uint32_t *)(raw + 0x020) = 0x000001CCU | UD_CUSTOM_FLAG_BIT;
      *(uint32_t *)(raw + 0x044) = 0xFFFFFFFFU;
      *(uint32_t *)(raw + 0x048) = 0xFFFFFFFFU;
      *(uint32_t *)(raw + 0x04C) = 0xFFFFFFFFU;
      *(uint32_t *)(raw + 0x050) = 0xFFFFFFFFU;
      *(uint32_t *)(raw + 0x108) = 0U;
      *(uint32_t *)(raw + 0x10C) = 0x00789908U;
    } else {
      *(uint32_t *)(raw + 0x020) = old_f | 0x0040U | UD_CUSTOM_FLAG_BIT;
    }

    const uint32_t dict_offset = 2 * i;
    const uint32_t dict_idx = (uint32_t)g_orig_text_count + dict_offset;
    CustomSong *custom = &custom_man.customs[i];

    // Apply optional visual badge ([CUSTOM]) in title or artist
    const char *tag = (g_config.custom_tag[0] != '\0') ? g_config.custom_tag : NULL;
    if (g_config.custom_tag_mode == 2 && tag) {
      format_custom_badge(g_tagged_titles[i], sizeof(g_tagged_titles[i]), custom->display_name, tag, 1);
      format_custom_badge(g_tagged_artists[i], sizeof(g_tagged_artists[i]), custom->artist_name, NULL, 0);
    } else if (g_config.custom_tag_mode == 1 && tag) {
      format_custom_badge(g_tagged_titles[i], sizeof(g_tagged_titles[i]), custom->display_name, NULL, 0);
      format_custom_badge(g_tagged_artists[i], sizeof(g_tagged_artists[i]), custom->artist_name, tag, 0);
    } else {
      format_custom_badge(g_tagged_titles[i], sizeof(g_tagged_titles[i]), custom->display_name, NULL, 0);
      format_custom_badge(g_tagged_artists[i], sizeof(g_tagged_artists[i]), custom->artist_name, NULL, 0);
    }

    dict_table[dict_idx] = (uint8_t *)g_tagged_titles[i];
    dict_table[dict_idx + 1] = (uint8_t *)g_tagged_artists[i];

    song_info->id = (int)hash_custom_song_id(custom->name_internal);
    song_info->internal_name_1 = custom->name_internal;
    song_info->internal_name_2 = custom->name_internal;
    song_info->song_title_id = (int)dict_idx;
    song_info->artist_id = (int)(dict_idx + 1);
    song_info->difficulty_id = (int)(diff_off + (uint32_t)custom->difficulty);
    song_info->genre_id = (int)(genre_off + (uint32_t)custom->genre);
    song_info->era_id = (int)(era_off + (uint32_t)custom->era);

    TrackDifficulties track_diffs = custom->track_diffs;
    song_info->drum_diff = track_diffs.drum_diff;
    song_info->guitar_diff = track_diffs.guitar_diff;
    song_info->bass_diff = track_diffs.bass_diff;
    song_info->vocal_diff = track_diffs.vocal_diff;
    song_info->band_diff = track_diffs.band_diff;
  }

  dict_table[(uint32_t)g_orig_text_count + custom_count * 2U] = (uint8_t *)"";
  _sw((uint32_t)g_orig_text_count + custom_count * 2 + 1, g_profile.dict_count_addr);
  // Add extra +1 so the game indexes custom songs properly
  _sw((uint32_t)g_orig_song_count + custom_count + 1, sc1_addr);
  _sw((uint32_t)g_orig_song_count + custom_count + 1, sc2_addr);

  g_customs_injected = 1;
  return 1;
}

static int (*orig_set_icon_text)(uint32_t a0, const uint8_t *a1, uint32_t a2, uint32_t a3) = NULL;
static const uint8_t g_custom_icon_utf8[4]  __attribute__((aligned(4))) = { 0xD1U, 0x8BU, 0x00U, 0x00U };
static const uint8_t g_custom_icon_utf16[4] __attribute__((aligned(4))) = { 0x4BU, 0x04U, 0x00U, 0x00U };
static int g_last_row_was_custom = 0;

// 20x20 Rock Band-style circular badge with neon-cyan ring & white-hot lightning bolt
static const char g_custom_icon_art[20][21] = {
  ".......KKKKKK.......",
  ".....KKDCNNCDKK.....",
  "...KKDNNKKKKNNDKK...",
  "..KCNNDKKNNKKDNNCK..",
  "..KNDDKKNIWKKKDDNK..",
  ".KCNDKKNIWWKKKKDNCK.",
  ".KNDKKNIWWKKKKKKDNK.",
  ".KNKKNIWWKKKKKKKKNK.",
  "KCNKKNIWWWWWWKKKKNCK",
  "KNKKKNWWWWWWWNKKKKNK",
  "KNKKKKKKNIWWWNKKKKNK",
  "KCNKKKKKNIWWKKKKKNCK",
  ".KNKKKKNIWWKKKKKKNK.",
  ".KNDKKNIWWKKKKKKDNK.",
  ".KCNDKNIWKKKKKKDNCK.",
  "..KNDDKNWKKKKKDDNK..",
  "..KCNNDKKKKKKDNNCK..",
  "...KKDNNKKKKNNDKK...",
  ".....KKDCNNCDKK.....",
  ".......KKKKKK......."
};

static uint8_t custom_icon_char_to_idx(char c) {
  switch (c) {
    case 'K': return 71U;  // Pure black (existing CLUT)
    case 'D': return 55U;  // Deep teal/cyan (unused CLUT slot)
    case 'C': return 57U;  // Rich cyan (unused CLUT slot)
    case 'N': return 188U; // Bright neon cyan (unused CLUT slot)
    case 'I': return 197U; // Ice-white cyan highlight (unused CLUT slot)
    case 'W': return 255U; // Pure white (existing CLUT)
    default:  return 0U;   // Transparent
  }
}

static void paint_lightning_cell(volatile uint8_t *pix, uint32_t cell_x, uint32_t cell_y) {
  for (uint32_t y = 0; y < 20U; y++) {
    uint32_t py = cell_y + y;
    uint32_t by = py >> 3;
    uint32_t iy = py & 7U;
    for (uint32_t x = 0; x < 20U; x++) {
      uint32_t px = cell_x + x;
      uint32_t bx = px >> 4;
      uint32_t ix = px & 15U;
      uint32_t swiz_off = ((by * 8U + bx) * 128U) + (iy * 16U) + ix;
      pix[swiz_off] = custom_icon_char_to_idx(g_custom_icon_art[y][x]);
    }
  }
}

static int patch_icons_sm_at(uint32_t tex_hdr) {
  if (!IS_VALID_USER_PTR(tex_hdr) || !IS_VALID_USER_PTR(tex_hdr - 0x280U)) {
    return 0;
  }
  if (*(volatile uint32_t *)(tex_hdr + 0x00U) != 0x7F202003U ||
      *(volatile uint32_t *)(tex_hdr + 0x04U) != 0x7F800080U) {
    return 0;
  }
  if (memcmp((const void *)(tex_hdr + 0x2DU), "IconsSM-0", 10) != 0) {
    return 0;
  }

  uint32_t pix_addr  = *(volatile uint32_t *)(tex_hdr + 0x08U);
  uint32_t clut_addr = *(volatile uint32_t *)(tex_hdr + 0x0CU);
  uint32_t font_hdr  = tex_hdr - 0x280U;
  if (!IS_VALID_USER_PTR(pix_addr) || !IS_VALID_USER_PTR(clut_addr)) {
    return 0;
  }
  if (*(volatile uint32_t *)(font_hdr + 0x00U) != 0x01080801U) {
    return 0;
  }

  uint32_t glyph_cnt = *(volatile uint32_t *)(font_hdr + 0x08U);
  if (glyph_cnt == 29U && *(volatile uint16_t *)(font_hdr + 0x22U) == 28U) {
    return 1; // Already patched!
  }
  if (glyph_cnt != 28U) {
    return 0;
  }

  // 1. Write 4 neon-cyan RGBA8888 colors into unused CLUT slots [55, 57, 188, 197]
  volatile uint32_t *clut = (volatile uint32_t *)clut_addr;
  clut[55]  = 0xFF825F00U; // (  0,  95, 130, 255) deep teal/cyan
  clut[57]  = 0xFFEBC300U; // (  0, 195, 235, 255) rich cyan
  clut[188] = 0xFFFFF528U; // ( 40, 245, 255, 255) bright neon cyan
  clut[197] = 0xFFFFFFB9U; // (185, 255, 255, 255) ice-white cyan

  // 2. Paint 20x20 lightning badge into empty cell (43, 87) for glyph U+044B.
  //    In pure 0-DLC mode (zero official DLCs installed), also replace cell (1, 87)
  //    (U+0448) directly so every custom song displays the neon lightning icon everywhere!
  volatile uint8_t *pix = (volatile uint8_t *)pix_addr;
  paint_lightning_cell(pix, 43U, 87U);
  if (g_using_disc_template) {
    paint_lightning_cell(pix, 1U, 87U);
  }

  // 3. Register glyph #28 (U+044B) in IconsSM font table & 64-bucket hash table (0x044B & 0x3F = 0x0B -> +0x22)
  volatile uint32_t *g28 = (volatile uint32_t *)(font_hdr + 0x250U);
  g28[0] = 0x002B044BU; // char=0x044B, x=43 (0x2B)
  g28[1] = 0x00000057U; // y=87 (0x57)
  g28[2] = 0x01011616U; // adv_x=22, adv_y=22, off_x=1, off_y=1
  g28[3] = 0x00001414U; // w=20, h=20
  *(volatile uint16_t *)(font_hdr + 0x22U) = 28U;
  *(volatile uint32_t *)(font_hdr + 0x08U) = 29U;

  sceKernelDcacheWritebackInvalidateAll();
  ud_log("Patched custom lightning icon into IconsSM @ 0x%08X (mode=%s)",
         (unsigned int)tex_hdr, g_using_disc_template ? "0-DLC direct+U+044B" : "mixed U+044B");
  return 1;
}

static int ensure_custom_icon_atlas_patched(void) {
  int patched = 0;
  // Fast path: standard Quickplay IconsSM-0 address
  if (patch_icons_sm_at(0x098FFB60U)) {
    patched = 1;
    // Also check if already patched so we don't scan every frame
    if (*(volatile uint32_t *)(0x098FFB60U - 0x280U + 0x08U) == 29U) {
      return 1;
    }
  }
  // Scan UI heap for all loaded copies of IconsSM-0 (Quickplay, Setlist, Tour)
  for (uint32_t a = 0x08F00000U; a < 0x0B800000U; a += 16U) {
    if (*(volatile uint32_t *)a == 0x7F202003U &&
        *(volatile uint32_t *)(a + 4U) == 0x7F800080U &&
        patch_icons_sm_at(a)) {
      patched = 1;
    }
  }
  return patched;
}

static int h_set_widget_text(uint32_t a0, const uint8_t *a1, uint32_t a2, uint32_t a3) {
  static int glyph_logs = 0;
  const uint8_t *use_str = a1;

  if (IS_VALID_USER_PTR(a1)) {
    uintptr_t p = (uintptr_t)a1;
    uintptr_t t_start = (uintptr_t)g_tagged_titles;
    uintptr_t t_end   = (uintptr_t)(g_tagged_titles + MAX_CUSTOMS);
    uintptr_t a_start = (uintptr_t)g_tagged_artists;
    uintptr_t a_end   = (uintptr_t)(g_tagged_artists + MAX_CUSTOMS);

    if (p >= t_start && p < t_end) {
      g_last_row_was_custom = 1;
    } else if (a1[0] == 0xD1U && a1[1] == 0x88U && a1[2] == 0x00U) {
      int atlas_ok = ensure_custom_icon_atlas_patched();
      if (glyph_logs < 4) {
        glyph_logs++;
        ud_log("[ICON_GLYPH #%d] ra=0x%08X dst=0x%08X custom=%d atlas=%d",
               glyph_logs, (unsigned int)__builtin_return_address(0),
               (unsigned int)a0,
               (g_using_disc_template || g_last_row_was_custom) ? 1 : 0, atlas_ok);
      }
      if (atlas_ok && (g_using_disc_template || g_last_row_was_custom)) {
        use_str = g_custom_icon_utf8;
      }
      g_last_row_was_custom = 0;
    } else if (a1[0] == 0x48U && a1[1] == 0x04U && a1[2] == 0x00U) {
      int atlas_ok = ensure_custom_icon_atlas_patched();
      if (atlas_ok && (g_using_disc_template || g_last_row_was_custom)) {
        use_str = g_custom_icon_utf16;
      }
      g_last_row_was_custom = 0;
    } else if (!(p >= a_start && p < a_end) && a1[0] >= 0x21U && a1[0] < 0x80U) {
      g_last_row_was_custom = 0;
    }
  }

  return orig_set_icon_text(a0, use_str, a2, a3);
}

static int (*verify_files)(uint32_t *param_1, uint32_t *param_2) = NULL;
static int h_verify_files(uint32_t *param_1, uint32_t *param_2) {
  inject_custom_songs_into_tables("h_verify_files");
  return verify_files(param_1, param_2);
}

/*
 * Hot-refresh API for companion rbmulti plugin (protocol-compatible with mabifield/rbcustoms):
 * rbmulti inspects jal @ 0x08A2E7C4 -> target t -> checks R32(t-8) == 0x41434252 ("RBCA")
 * and calls R32(t-4)(folder) on the game thread after receiving a custom song over Wi-Fi.
 */
static int ud_api_refresh(const char *folder) {
  ud_log("rbmulti refresh requested for '%s'", folder ? folder : "(all)");
  // Restore original game song/dict counts before re-injecting so songs are never duplicated
  if (g_customs_injected && g_orig_song_count > 0 && g_orig_text_count > 0) {
    uint32_t song_mgr = *(volatile uint32_t *)0x08C0B65CU;
    uint32_t sc1_addr = IS_VALID_USER_PTR(song_mgr) ? (song_mgr + 0x30U) : g_profile.song_count1_addr;
    uint32_t sc2_addr = IS_VALID_USER_PTR(song_mgr) ? song_mgr : g_profile.song_count2_addr;
    _sw((uint32_t)g_orig_song_count, sc1_addr);
    _sw((uint32_t)g_orig_song_count, sc2_addr);
    _sw((uint32_t)g_orig_text_count, g_profile.dict_count_addr);
    g_customs_injected = 0;
  }
  init_custom_manager(&custom_man);
  discover_customs(&custom_man);
  if (custom_man.custom_count == 0) {
    return 1;
  }
  int ok = inject_custom_songs_into_tables("rbmulti_refresh");
  return ok ? 1 : 0;
}

static uint32_t g_verify_tramp[4] __attribute__((aligned(16)));

static uint8_t g_shot_row[480 * 3] __attribute__((aligned(4)));

// Compact 5x7 uppercase bitmap font (row bits b4..b0) for on-screen screenshot toast
static const uint8_t *toast_glyph_5x7(char c) {
  static const uint8_t g_space[7] = {0x00,0x00,0x00,0x00,0x00,0x00,0x00};
  static const uint8_t g_colon[7] = {0x00,0x04,0x04,0x00,0x04,0x04,0x00};
  static const uint8_t g_dot[7]   = {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C};
  static const uint8_t g_under[7] = {0x00,0x00,0x00,0x00,0x00,0x00,0x1F};
  static const uint8_t g_excl[7]  = {0x04,0x04,0x04,0x04,0x04,0x00,0x04};
  static const uint8_t g_digits[10][7] = {
    {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, // 0
    {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, // 1
    {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}, // 2
    {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}, // 3
    {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, // 4
    {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, // 5
    {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, // 6
    {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, // 7
    {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, // 8
    {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, // 9
  };
  static const uint8_t g_alpha[26][7] = {
    {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, // A
    {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, // B
    {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, // C
    {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}, // D
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, // E
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, // F
    {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, // G
    {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, // H
    {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, // I
    {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, // J
    {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, // K
    {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, // L
    {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, // M
    {0x11,0x19,0x15,0x13,0x11,0x11,0x11}, // N
    {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, // O
    {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, // P
    {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, // Q
    {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, // R
    {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, // S
    {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, // T
    {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, // U
    {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, // V
    {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}, // W
    {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, // X
    {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, // Y
    {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, // Z
  };
  if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
  if (c >= '0' && c <= '9') return g_digits[c - '0'];
  if (c >= 'A' && c <= 'Z') return g_alpha[c - 'A'];
  if (c == ':') return g_colon;
  if (c == '.') return g_dot;
  if (c == '_') return g_under;
  if (c == '!') return g_excl;
  return g_space;
}

static inline void vram_put_pixel(uintptr_t base, int stride, int pfmt, int x, int y,
                                  uint8_t r, uint8_t g, uint8_t b) {
  if (x < 0 || x >= 480 || y < 0 || y >= 272) return;
  if (pfmt == PSP_DISPLAY_PIXEL_FORMAT_8888) {
    ((volatile uint32_t *)base)[y * stride + x] =
      0xFF000000U | ((uint32_t)b << 16) | ((uint32_t)g << 8) | (uint32_t)r;
  } else {
    uint16_t val;
    if (pfmt == PSP_DISPLAY_PIXEL_FORMAT_565) {
      val = (uint16_t)(((b >> 3) << 11) | ((g >> 2) << 5) | (r >> 3));
    } else if (pfmt == PSP_DISPLAY_PIXEL_FORMAT_5551) {
      val = (uint16_t)(0x8000U | ((b >> 3) << 10) | ((g >> 3) << 5) | (r >> 3));
    } else {
      val = (uint16_t)(0xF000U | ((b >> 4) << 8) | ((g >> 4) << 4) | (r >> 4));
    }
    ((volatile uint16_t *)base)[y * stride + x] = val;
  }
}

static void show_toast_overlay(const char *msg, int frames) {
  int len = (int)strlen(msg);
  if (len <= 0 || len > 48) return;
  int text_w = len * 6 - 1;
  int box_w = text_w + 16;
  int box_h = 17;
  int bx = (480 - box_w) / 2;
  int by = 6;

  for (int f = 0; f < frames && g_running; f++) {
    sceDisplayWaitVblankStart();
    void *vram = NULL;
    int buf_w = 0, pfmt = 0;
    if (sceDisplayGetFrameBuf(&vram, &buf_w, &pfmt, PSP_DISPLAY_SETBUF_IMMEDIATE) < 0 ||
        !vram || buf_w < 480) {
      continue;
    }
    uintptr_t base = (uintptr_t)vram;
    if ((base & 0x3FFFFFFFU) >= 0x04000000U && (base & 0x3FFFFFFFU) < 0x04200000U) {
      base |= 0x40000000U;
    }

    // Draw dark banner with glowing neon-cyan border
    for (int y = by; y < by + box_h; y++) {
      for (int x = bx; x < bx + box_w; x++) {
        int border = (y == by || y == by + box_h - 1 || x == bx || x == bx + box_w - 1);
        if (border) {
          vram_put_pixel(base, buf_w, pfmt, x, y, 40, 245, 255);
        } else {
          vram_put_pixel(base, buf_w, pfmt, x, y, 8, 18, 26);
        }
      }
    }

    // Draw crisp white text
    int tx = bx + 8;
    int ty = by + 5;
    for (int i = 0; i < len; i++) {
      const uint8_t *g = toast_glyph_5x7(msg[i]);
      for (int row = 0; row < 7; row++) {
        uint8_t bits = g[row];
        for (int col = 0; col < 5; col++) {
          if (bits & (1U << (4 - col))) {
            vram_put_pixel(base, buf_w, pfmt, tx + i * 6 + col, ty + row, 255, 255, 255);
          }
        }
      }
    }
  }
}

static void convert_vram_row_to_bgr24(const void *vram_base, int buf_w, int pfmt,
                                      int y, uint32_t w, uint8_t *dst_row) {
  if (pfmt == PSP_DISPLAY_PIXEL_FORMAT_8888) {
    const uint32_t *src = (const uint32_t *)vram_base + (size_t)y * (size_t)buf_w;
    for (uint32_t x = 0; x < w; x++) {
      uint32_t p = src[x];
      dst_row[x * 3 + 0] = (uint8_t)((p >> 16) & 0xFFU);
      dst_row[x * 3 + 1] = (uint8_t)((p >> 8) & 0xFFU);
      dst_row[x * 3 + 2] = (uint8_t)(p & 0xFFU);
    }
  } else {
    const uint16_t *src = (const uint16_t *)vram_base + (size_t)y * (size_t)buf_w;
    for (uint32_t x = 0; x < w; x++) {
      uint16_t p = src[x];
      uint8_t r, g, b;
      if (pfmt == PSP_DISPLAY_PIXEL_FORMAT_565) {
        r = (uint8_t)((p & 0x1FU) << 3);
        g = (uint8_t)(((p >> 5) & 0x3FU) << 2);
        b = (uint8_t)(((p >> 11) & 0x1FU) << 3);
      } else if (pfmt == PSP_DISPLAY_PIXEL_FORMAT_5551) {
        r = (uint8_t)((p & 0x1FU) << 3);
        g = (uint8_t)(((p >> 5) & 0x1FU) << 3);
        b = (uint8_t)(((p >> 10) & 0x1FU) << 3);
      } else {
        r = (uint8_t)((p & 0x0FU) * 17U);
        g = (uint8_t)(((p >> 4) & 0x0FU) * 17U);
        b = (uint8_t)(((p >> 8) & 0x0FU) * 17U);
      }
      dst_row[x * 3 + 0] = b;
      dst_row[x * 3 + 1] = g;
      dst_row[x * 3 + 2] = r;
    }
  }
}

static void save_screenshot_bmp(void) {
  const uint32_t w = 480, h = 272;
  const uint32_t img_size = w * h * 3;
  const uint32_t file_size = 54 + img_size;

  // 1. Resolve output directory & filename BEFORE grabbing VRAM (no MS0 latency mid-frame)
  const char *drive = (g_plugin_dir[0] == 'e' || g_plugin_dir[0] == 'E') ? "ef0:" : "ms0:";
  char dir1[64], dir2[96], path[128], fname[24];
  strcpy(dir1, drive);
  strcat(dir1, "/PICTURE");
  strcpy(dir2, dir1);
  strcat(dir2, "/UnpluggedDeluxe");
  sceIoMkdir(dir1, 0777);
  sceIoMkdir(dir2, 0777);

  static int next_shot_idx = 1;
  SceIoStat st;
  while (next_shot_idx < 999) {
    fname[0] = 'R'; fname[1] = 'B'; fname[2] = 'U'; fname[3] = '_';
    fname[4] = (char)('0' + (next_shot_idx / 100) % 10);
    fname[5] = (char)('0' + (next_shot_idx / 10) % 10);
    fname[6] = (char)('0' + (next_shot_idx % 10));
    fname[7] = '.'; fname[8] = 'b'; fname[9] = 'm'; fname[10] = 'p'; fname[11] = '\0';
    strcpy(path, dir2);
    strcat(path, "/");
    strcat(path, fname);
    if (sceIoGetstat(path, &st) < 0) {
      break;
    }
    next_shot_idx++;
  }

  // 2. Sync to VBlank and snapshot the live front buffer atomically into RAM (~2.5ms, zero tearing!)
  sceDisplayWaitVblankStart();
  void *vram = NULL;
  int buf_w = 0;
  int pfmt = 0;
  if (sceDisplayGetFrameBuf(&vram, &buf_w, &pfmt, PSP_DISPLAY_SETBUF_IMMEDIATE) < 0 ||
      !vram || buf_w < 480) {
    return;
  }

  uintptr_t base = (uintptr_t)vram;
  if ((base & 0x3FFFFFFFU) >= 0x04000000U && (base & 0x3FFFFFFFU) < 0x04200000U) {
    base |= 0x40000000U;
  }

  uint32_t bpp = (pfmt == PSP_DISPLAY_PIXEL_FORMAT_8888) ? 4U : 2U;
  uint32_t raw_size = (uint32_t)buf_w * h * bpp;
  SceUID raw_uid = sceKernelAllocPartitionMemory(
      PSP_MEMORY_PARTITION_USER, "UD_RAW", PSP_SMEM_High, raw_size, NULL);
  void *raw_buf = (raw_uid >= 0) ? sceKernelGetBlockHeadAddr(raw_uid) : NULL;
  if (raw_buf) {
    const volatile uint32_t *src32 = (const volatile uint32_t *)base;
    uint32_t *dst32 = (uint32_t *)raw_buf;
    uint32_t nwords = raw_size >> 2;
    for (uint32_t i = 0; i < nwords; i++) {
      dst32[i] = src32[i];
    }
  }

  SceUID fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
  if (fd < 0) {
    if (raw_uid >= 0) sceKernelFreePartitionMemory(raw_uid);
    ud_log("Screenshot failed: could not create %s (0x%08X)", path, (unsigned int)fd);
    show_toast_overlay("ERROR AL GUARDAR CAPTURA!", 60);
    return;
  }

  uint8_t hdr[54];
  memset(hdr, 0, sizeof(hdr));
  hdr[0] = 'B'; hdr[1] = 'M';
  hdr[2] = (uint8_t)(file_size & 0xFF);
  hdr[3] = (uint8_t)((file_size >> 8) & 0xFF);
  hdr[4] = (uint8_t)((file_size >> 16) & 0xFF);
  hdr[5] = (uint8_t)((file_size >> 24) & 0xFF);
  hdr[10] = 54;
  hdr[14] = 40;
  hdr[18] = (uint8_t)(w & 0xFF); hdr[19] = (uint8_t)((w >> 8) & 0xFF);
  hdr[22] = (uint8_t)(h & 0xFF); hdr[23] = (uint8_t)((h >> 8) & 0xFF);
  hdr[26] = 1;
  hdr[28] = 24;
  hdr[34] = (uint8_t)(img_size & 0xFF);
  hdr[35] = (uint8_t)((img_size >> 8) & 0xFF);
  hdr[36] = (uint8_t)((img_size >> 16) & 0xFF);
  hdr[37] = (uint8_t)((img_size >> 24) & 0xFF);

  const void *src_fb = raw_buf ? raw_buf : (const void *)base;

  // 3. Fast single-write path when RAM permits (10x faster on Memory Stick)
  SceUID bmp_uid = sceKernelAllocPartitionMemory(
      PSP_MEMORY_PARTITION_USER, "UD_BMP", PSP_SMEM_High, file_size, NULL);
  uint8_t *bmp_buf = (bmp_uid >= 0) ? (uint8_t *)sceKernelGetBlockHeadAddr(bmp_uid) : NULL;
  if (bmp_buf) {
    memcpy(bmp_buf, hdr, sizeof(hdr));
    uint8_t *out_row = bmp_buf + 54;
    for (int y = (int)h - 1; y >= 0; y--) {
      convert_vram_row_to_bgr24(src_fb, buf_w, pfmt, y, w, out_row);
      out_row += w * 3;
    }
    sceIoWrite(fd, bmp_buf, file_size);
    sceKernelFreePartitionMemory(bmp_uid);
  } else {
    sceIoWrite(fd, hdr, sizeof(hdr));
    for (int y = (int)h - 1; y >= 0; y--) {
      convert_vram_row_to_bgr24(src_fb, buf_w, pfmt, y, w, g_shot_row);
      sceIoWrite(fd, g_shot_row, sizeof(g_shot_row));
    }
  }

  if (raw_uid >= 0) {
    sceKernelFreePartitionMemory(raw_uid);
  }
  sceIoClose(fd);
  next_shot_idx++;
  ud_log("Screenshot saved: %s (fmt=%d, stride=%d, atomic=%d)", path, pfmt, buf_w, raw_buf ? 1 : 0);

  // Display sleek on-screen confirmation banner AFTER saving the clean BMP
  char toast[48];
  strcpy(toast, "CAPTURA: ");
  strcat(toast, fname);
  show_toast_overlay(toast, 65);
}

static int check_song_end(SceSize args, void *argp) {
  (void)args;
  (void)argp;

  uint32_t *game_obj_ptr = (uint32_t *)(g_profile.game_obj_ptr_addr);
  int last_tick = -1;
  int stalled_secs = 0;
  int gameplay_probed = 0;
  int active_secs = 0;
  int sub_ticks = 0;
  int shot_latched = 0;
  uint32_t last_note_cnt = (g_boot_ipc && g_boot_ipc[0] == 0x55444950U) ? g_boot_ipc[1] : 0U;

  while (g_running) {
    sceKernelDelayThread(50000); // 50ms tick for instant Music Note / combo screenshot

    if (!g_running) {
      break;
    }

    // Trigger screenshot on hardware Music Note (♪) button via UDBootstrap IPC OR L+R+SELECT fallback
    int take_shot = 0;
    if (g_boot_ipc && g_boot_ipc[0] == 0x55444950U) {
      uint32_t cur_note = g_boot_ipc[1];
      if (cur_note != last_note_cnt) {
        last_note_cnt = cur_note;
        take_shot = 1;
      }
    }
    if (!take_shot) {
      SceCtrlData pad;
      if (sceCtrlPeekBufferPositive(&pad, 1) > 0) {
        const unsigned int combo = PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_SELECT;
        if ((pad.Buttons & combo) == combo) {
          if (!shot_latched) {
            shot_latched = 1;
            take_shot = 1;
          }
        } else {
          shot_latched = 0;
        }
      }
    }
    if (take_shot) {
      save_screenshot_bmp();
      if (g_boot_ipc && g_boot_ipc[0] == 0x55444950U) {
        last_note_cnt = g_boot_ipc[1];
      }
    }

    sub_ticks++;
    if (sub_ticks < 20) {
      continue;
    }
    sub_ticks = 0;

    // Safety guard: re-inject if the game ever reloads its SongManager table,
    // and ensure IconsSM-0 custom lightning icon is patched whenever UI_1 is loaded!
    if (g_customs_injected && g_orig_song_count > 0 && custom_man.custom_count > 0) {
      uint32_t song_mgr = *(volatile uint32_t *)0x08C0B65CU;
      uint32_t sc1_addr = IS_VALID_USER_PTR(song_mgr) ? (song_mgr + 0x30U) : g_profile.song_count1_addr;
      int cur_sc = (int)_lw(sc1_addr);
      uint32_t expected_sc = (uint32_t)g_orig_song_count + custom_man.custom_count + 1U;
      if ((uint32_t)cur_sc != expected_sc && cur_sc > 0 && cur_sc <= 256) {
        g_customs_injected = 0;
        inject_custom_songs_into_tables("reinject");
      }
      // Fast O(1) check on standard Quickplay IconsSM-0 address; repatches automatically after gameplay!
      if (g_config.custom_icon &&
          *(volatile uint32_t *)0x098FFB60U == 0x7F202003U &&
          *(volatile uint32_t *)(0x098FFB60U - 0x280U + 0x08U) == 28U) {
        ensure_custom_icon_atlas_patched();
      }
    }

    if (!g_config.auto_end_song) {
      continue;
    }

    uint32_t game_obj = *game_obj_ptr;
    if (!IS_VALID_USER_PTR(game_obj)) {
      last_tick = -1;
      stalled_secs = 0;
      active_secs = 0;
      continue;
    }

    float *ticks_ptr = (float *)(game_obj + 0x658);
    int tick = (int)(*ticks_ptr);

    if (tick <= 0) {
      last_tick = tick;
      stalled_secs = 0;
      active_secs = 0;
      continue;
    }

    if (!(*(volatile uint32_t *)(g_profile.song_active_flag_addr))) {
      stalled_secs = 0;
      active_secs = 0;
      continue;
    }

    active_secs++;
    if (g_config.debug_dump && active_secs == 3 && gameplay_probed < 4) {
      gameplay_probed++;
      probe_score_candidates("in_gameplay_3s");
    }

    if (last_tick == tick) {
      stalled_secs++;
      if (stalled_secs >= 5) {
        *(volatile uint32_t *)(g_profile.force_end_flag_addr) = 1;
        stalled_secs = 0;
      }
    } else {
      stalled_secs = 0;
    }

    last_tick = tick;
  }

  return 0;
}

static int main_init(void) {
  config_load(g_plugin_dir, &g_config);
  ud_log_init(g_plugin_dir, g_config.enable_log);

  ud_log("=== Unplugged Deluxe %s (%s) ===",
         UD_VERSION_STR, bPPSSPP ? "PPSSPP" : "PSP Hardware");
  ud_log("Plugin dir: %s", g_plugin_dir);

  SceSize total_free = sceKernelTotalFreeMemSize();
  SceSize max_free = sceKernelMaxFreeMemSize();
  ud_log("User RAM free: total=%u KB, max_block=%u KB",
         (unsigned int)(total_free / 1024U),
         (unsigned int)(max_free / 1024U));

  detect_game_id(g_game_id, sizeof(g_game_id));
  ud_log("Detected Game ID: %s", g_game_id);

  init_dlc_directory(g_plugin_dir, g_game_id, g_config.custom_dir);

  if (resolve_game_profile(g_game_id, &g_config, &g_profile) < 0) {
    ud_log("ERROR: Unsupported region '%s' (%s). Plugin disabled safely to prevent crashes.",
           g_game_id, g_profile.name ? g_profile.name : "Unknown");
    return 0;
  }

  if (validate_profile_hooks(&g_profile) < 0) {
    ud_log("ERROR: Hook verification failed for '%s'. Skipping patches safely.", g_game_id);
    return 0;
  }

  // Save original npdrm-patched sceIoOpenAsync target
  uint32_t stub_open_async = JUMP_TARGET(*(volatile uint32_t *)(g_profile.jal_open_async));
  npdrm_sceIoOpenAsync = (int (*)(const char *, int, int))(stub_open_async);
  verify_files = (int (*)(uint32_t *, uint32_t *))(g_profile.verify_files_func);

  // Apply hooks and ATM bypass patches
  _sw(MAKE_CALL(&snoop_open_async), g_profile.jal_open_async);
  _sw(MAKE_JUMP(&h_game_init), g_profile.j_init_game);
  _sw(g_profile.file_size_patch_instr, g_profile.file_size_check_addr);
  _sw(0, g_profile.hash_check_addr);
  // Install RBCA header right before verify_files jump trampoline so rbmulti can call ud_api_refresh()
  g_verify_tramp[0] = 0x41434252U; // "RBCA"
  g_verify_tramp[1] = (uint32_t)&ud_api_refresh;
  g_verify_tramp[2] = MAKE_JUMP(&h_verify_files);
  g_verify_tramp[3] = 0U; // delay slot nop
  _sw(MAKE_CALL(&g_verify_tramp[2]), g_profile.jal_verify_files);

    // Hook ONLY the safe post-boot 0-DLC song-list loader calls (0x08A2E6E8, 0x08A2E824).
  // Also patch s2=0 (0x00009021) -> s2=1 (0x24120001) at 0x08A2E6F0 and 0x08A2E82C when
  // customs exist so the state machine exits with identical has_dlc=1 state as the DLC path!
  uint32_t disc_load_1 = g_profile.jal_verify_files - 0xDCU;  // 0x08A2E6E8
  uint32_t disc_load_2 = g_profile.jal_verify_files + 0x60U;  // 0x08A2E824
  if (IS_VALID_USER_PTR(disc_load_1) &&
      (*(volatile uint32_t *)disc_load_1 & 0xFC000000U) == JAL_OPCODE) {
    uint32_t target = JUMP_TARGET(*(volatile uint32_t *)disc_load_1);
    uint32_t jal_ins = MAKE_CALL(target);
    orig_load_songs = (int (*)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t))target;
    _sw(MAKE_CALL(&h_load_disc_songs_1), disc_load_1);
    if (*(volatile uint32_t *)(disc_load_1 + 8U) == 0x00009021U) {
      _sw(0x24120001U, disc_load_1 + 8U); // addu s2,zero,zero -> addiu s2,zero,1
    }
    ud_log("Hooked 0-DLC loader @ 0x%08X (target=0x%08X, s2=1)", (unsigned int)disc_load_1, (unsigned int)target);
    if (IS_VALID_USER_PTR(disc_load_2) && *(volatile uint32_t *)disc_load_2 == jal_ins) {
      _sw(MAKE_CALL(&h_load_disc_songs_1), disc_load_2);
      if (*(volatile uint32_t *)(disc_load_2 + 8U) == 0x00009021U) {
        _sw(0x24120001U, disc_load_2 + 8U);
      }
      ud_log("Hooked 0-DLC loader @ 0x%08X (target=0x%08X, s2=1)", (unsigned int)disc_load_2, (unsigned int)target);
    }
  }

  // Hook UI strcpy sites across Quickplay / Setlist / Tour (0x08880000..0x08A00000)
  // so custom songs display our exclusive neon-cyan lightning icon (U+044B) while official DLCs keep U+0448!
  if (g_config.custom_icon) {
    uint32_t jal_st = MAKE_CALL(0x08B293ECU);
    int st_cnt = 0;
    orig_set_icon_text = (int (*)(uint32_t, const uint8_t *, uint32_t, uint32_t))0x08B293ECU;
    for (uint32_t pc = 0x08880000U; pc < 0x08A00000U; pc += 4U) {
      if (*(volatile uint32_t *)pc == jal_st) {
        _sw(MAKE_CALL(&h_set_widget_text), pc);
        st_cnt++;
      }
    }
    ud_log("Hooked %d UI text sites for custom song icon", st_cnt);
  }

  // Hook all game IoFileMgrForUser calls (sceIoOpenAsync, sceIoOpen, sceIoGetstat)
  // so 2-file CUSTOMS/ folders and 0-DLC disc0 redirection work transparently!
  install_io_vfs_hooks(stub_open_async);

  sceKernelDcacheWritebackInvalidateAll();
  sceKernelIcacheInvalidateAll();
  ud_log("Applied all patches successfully for %s (%s)", g_profile.game_id, g_profile.name);

  probe_force_end_xrefs();

  init_custom_manager(&custom_man);
  discover_customs(&custom_man);

  if (g_config.auto_end_song || custom_man.custom_count > 0) {
    g_end_song_thid = sceKernelCreateThread("end_song_thrd", check_song_end, 64, 0x1000, 0, NULL);
    if (g_end_song_thid >= 0) {
      sceKernelStartThread(g_end_song_thid, 0, NULL);
    }
  }

  // Smart memory strategy:
  // At module_start (before RBU allocates its ~19MB heap), standard 24MB mode shows ~19.4MB free,
  // while 52MB Extra Memory / High Memory Layout shows ~46.4MB free.
  // Only pre-allocate custom heap at boot when Extra Memory is active (>= 28MB free);
  // otherwise defer allocation until a custom song is actually loaded to prevent first-logo crashes!
  int should_prealloc = 0;
  if (g_config.lazy_heap == 2) {
    should_prealloc = 1;
  } else if (g_config.lazy_heap == 0 && max_free >= (28U * 1024U * 1024U)) {
    should_prealloc = 1;
  }

  if (should_prealloc) {
    ensure_custom_heap((size_t)g_config.heap_size_kb * 1024U);
  } else {
    ud_log("Deferred custom heap allocation (max_free=%u KB < 28672 KB; 24MB RAM mode detected). "
           "Heap will allocate on song load. Tip: Enable Extra Memory / High Memory in CFW for 52MB mode.",
           (unsigned int)(max_free / 1024U));
  }

  return 0;
}

// PPSSPP checks modules to confirm the game's main module is loaded
static void CheckModulesPPSSPP(void) {
  SceUID modules[16];
  int count = 0;
  int bFoundMainModule = 0;
  int bFoundInternalModule = 0;

  if (sceKernelGetModuleIdList(modules, sizeof(modules), &count) >= 0) {
    SceKernelModuleInfo info;
    for (int i = 0; i < count; ++i) {
      info.size = sizeof(SceKernelModuleInfo);
      if (sceKernelQueryModuleInfo(modules[i], &info) < 0) {
        continue;
      }
      if (strcmp(info.name, MODULE_NAME_INTERNAL) == 0) {
        bFoundMainModule = 1;
      } else if (strcmp(info.name, MODULE_NAME) == 0) {
        bFoundInternalModule = 1;
      }
    }
  }

  if (bFoundInternalModule && bFoundMainModule) {
    main_init();
  }
}

int module_start(SceSize argc, void *argp) {
  if (sceIoDevctl("kemulator:", 0x00000003, NULL, 0, NULL, 0) == 0) {
    bPPSSPP = 1;
  }

  g_plugin_dir[0] = '\0';
  g_boot_ipc = NULL;
  if (argc > 0 && argp != NULL) {
    const char *raw = (const char *)argp;
    if (raw[0] != '\0') {
      char dir_copy[MAX_FILE_PATH_LEN];
      strncpy(dir_copy, raw, sizeof(dir_copy) - 1);
      dir_copy[sizeof(dir_copy) - 1] = '\0';

      // Optional "|0xXXXXXXXX" kernel IPC mailbox appended by UDBootstrap
      char *sep = strchr(dir_copy, '|');
      if (sep) {
        *sep = '\0';
        const char *hex = sep + 1;
        if (hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) hex += 2;
        uint32_t addr = 0;
        while (*hex) {
          char ch = *hex++;
          uint32_t d;
          if (ch >= '0' && ch <= '9') d = (uint32_t)(ch - '0');
          else if (ch >= 'a' && ch <= 'f') d = (uint32_t)(ch - 'a' + 10);
          else if (ch >= 'A' && ch <= 'F') d = (uint32_t)(ch - 'A' + 10);
          else break;
          addr = (addr << 4) | d;
        }
        if (IS_VALID_USER_PTR(addr) && *(volatile uint32_t *)addr == 0x55444950U) {
          g_boot_ipc = (volatile uint32_t *)addr;
        }
      }

      size_t len = strlen(dir_copy);
      if (len > 0 && len < sizeof(g_plugin_dir) - 1 && dir_copy[len - 1] == '/') {
        strncpy(g_plugin_dir, dir_copy, sizeof(g_plugin_dir) - 1);
        g_plugin_dir[sizeof(g_plugin_dir) - 1] = '\0';
      } else if (len > 0) {
        extract_dir_from_path(dir_copy, g_plugin_dir, sizeof(g_plugin_dir));
      }
    }
  }

  if (g_plugin_dir[0] == '\0') {
    if (bPPSSPP) {
      strcpy(g_plugin_dir, "ms0:/PSP/PLUGINS/UnpluggedDeluxe/");
    } else {
      strcpy(g_plugin_dir, "ms0:/SEPLUGINS/UnpluggedDeluxe/");
    }
  }

  if (bPPSSPP) {
    CheckModulesPPSSPP();
  } else {
    main_init();
  }

  return 0;
}

int module_stop(SceSize args, void *argp) {
  (void)args;
  (void)argp;

  g_running = 0;
  if (g_end_song_thid >= 0) {
    sceKernelWaitThreadEnd(g_end_song_thid, NULL);
    sceKernelDeleteThread(g_end_song_thid);
    g_end_song_thid = -1;
  }
  if (fixed_heap) {
    psp_free(fixed_heap);
    fixed_heap = NULL;
    fixed_heap_size = 0;
  }
  if (g_safe_dict_table) {
    psp_free(g_safe_dict_table);
    g_safe_dict_table = NULL;
  }
  if (g_safe_dict_aux2) {
    psp_free(g_safe_dict_aux2);
    g_safe_dict_aux2 = NULL;
  }
  if (g_safe_dict_aux3) {
    psp_free(g_safe_dict_aux3);
    g_safe_dict_aux3 = NULL;
  }
  g_safe_dict_cap = 0;
  return 0;
}
