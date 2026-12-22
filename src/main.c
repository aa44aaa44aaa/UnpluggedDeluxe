#include <pspsdk.h>
#include <pspuser.h>
#include <pspctrl.h>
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
#define MODULE_VERSION_MINOR 4

PSP_MODULE_INFO(MODULE_NAME, 0, MODULE_VERSION_MAJOR, MODULE_VERSION_MINOR);
// CRITICAL: Never let newlib reserve user RAM in a game plugin!
// PSP_HEAP_SIZE_MAX() in upstream starved Rock Band Unplugged on 24MB user RAM.
PSP_HEAP_SIZE_KB(0);

// Imports from src/imports.S & src/hook_game_init.S
extern void sceKernelDcacheWritebackInvalidateAll(void);
extern void sceKernelIcacheInvalidateAll(void);
extern void h_game_init(void);

static int bPPSSPP = 0;
static volatile int g_running = 1;
static SceUID g_end_song_thid = -1;

static char g_plugin_dir[MAX_FILE_PATH_LEN] __attribute__((aligned(4)));
static char g_game_id[16] __attribute__((aligned(4)));
static UDConfig g_config __attribute__((aligned(4)));
static GameProfile g_profile __attribute__((aligned(4)));

static char last_file[MAX_FILE_PATH_LEN] __attribute__((aligned(4)));
static void *fixed_heap __attribute__((aligned(4))) = NULL;
static size_t fixed_heap_size = 0;
static uint8_t **g_safe_dict_table __attribute__((aligned(4))) = NULL;
static uint32_t g_safe_dict_cap = 0;
static char g_tagged_titles[MAX_CUSTOMS][64] __attribute__((aligned(4)));
static char g_tagged_artists[MAX_CUSTOMS][64] __attribute__((aligned(4)));
static BumpAllocator allocator __attribute__((aligned(4)));
static CustomManager custom_man __attribute__((aligned(4)));
static int g_using_disc_template = 0;

static const char *DISC_TEMPLATE_BEATMATCH = "disc0:/PSP_GAME/USRDIR/MUSIC/AQUALUNG/BEATMATCH.STR";
static const char *DISC_TEMPLATE_PREVIEW   = "disc0:/PSP_GAME/USRDIR/MUSIC/AQUALUNG/AQUALUNG_PREVIEW.AT3";
static const char g_synth_dlc_tag[]        = "2009-09-29-18-01";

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
    if (paths->preview_name[0] != '\0' &&
        build_custom_file_path(paths, paths->preview_name, buf, buf_size) == 0 &&
        file_exists_stat(buf)) {
      return buf;
    }
    if (!g_using_disc_template && custom_man.shared_preview_path[0] != '\0') {
      return custom_man.shared_preview_path;
    }
    return DISC_TEMPLATE_PREVIEW;
  } else if (g_using_disc_template && log_tag) {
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
    if (strip_npdrm) {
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

      if (g_config.debug_dump && music_open_logs < 30 && strcmp(filename, last_logged_music) != 0) {
        strncpy(last_logged_music, filename, sizeof(last_logged_music) - 1);
        last_logged_music[sizeof(last_logged_music) - 1] = '\0';
        music_open_logs++;
        ud_log("  [IO_ASYNC #%d] %s", music_open_logs, filename);
      }
    }
  }
  return npdrm_sceIoOpenAsync(open_path, flags, mode);
}

static int h_sceIoOpen(const char *filename, int flags, int mode) {
  char redirect_buf[MAX_FILE_PATH_LEN];
  const char *open_path = filename;
  if (filename) {
    int is_custom = 0;
    int strip_npdrm = 0;
    open_path = resolve_custom_io_path(filename, redirect_buf, sizeof(redirect_buf), 2, &is_custom, &strip_npdrm);
    if (strip_npdrm) {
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
  return orig_sceIoOpen(open_path, flags, mode);
}

static int h_sceIoGetstat(const char *filename, SceIoStat *stat) {
  char redirect_buf[MAX_FILE_PATH_LEN];
  const char *stat_path = filename;
  if (filename) {
    stat_path = resolve_custom_io_path(filename, redirect_buf, sizeof(redirect_buf), 3, NULL, NULL);
  }
  return orig_sceIoGetstat(stat_path, stat);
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

  // Locate the game's IoFileMgrForUser stub table and verify against known sceIoOpenAsync stub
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
    if (strcmp(t->libname, "IoFileMgrForUser") != 0) {
      continue;
    }

    int verified = 0;
    uint32_t found_open = 0;
    uint32_t found_getstat = 0;
    for (uint16_t k = 0; k < t->stubcount; k++) {
      uint32_t nid = t->nidtable[k];
      uint32_t stub_addr = t->stubtable + (uint32_t)k * 8U;
      if (nid == 0x89AA9906U && stub_addr == stub_open_async) {
        verified = 1;
      } else if (nid == 0x109F50BCU) {
        found_open = stub_addr;
      } else if (nid == 0xACE946E8U) {
        found_getstat = stub_addr;
      }
    }

    if (verified) {
      stub_open = found_open;
      stub_getstat = found_getstat;
      break;
    }
  }

  uint32_t jal_oa = MAKE_CALL(stub_open_async);
  uint32_t jal_o  = stub_open ? MAKE_CALL(stub_open) : 0;
  uint32_t jal_gs = stub_getstat ? MAKE_CALL(stub_getstat) : 0;

  if (stub_open)    orig_sceIoOpen = (int (*)(const char *, int, int))stub_open;
  if (stub_getstat) orig_sceIoGetstat = (int (*)(const char *, SceIoStat *))stub_getstat;

  int cnt_oa = 0, cnt_o = 0, cnt_gs = 0;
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
    }
  }

  ud_log("VFS hooks installed: openAsync=%d open=%d getstat=%d (stubs 0x%08X / 0x%08X / 0x%08X)",
         cnt_oa, cnt_o, cnt_gs,
         (unsigned int)stub_open_async, (unsigned int)stub_open, (unsigned int)stub_getstat);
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
        // Baked-in DLC SongInfo entry (exists in RAM even when 0 DLC files are on MS0!)
        if (!dlc_tmpl || IS_VALID_USER_PTR(dlc_ptr)) {
          dlc_tmpl = si;
        }
      } else if (!disc_tmpl) {
        disc_tmpl = si;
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

static int (*verify_files)(uint32_t *param_1, uint32_t *param_2) = NULL;
static int h_verify_files(uint32_t *param_1, uint32_t *param_2) {
  static int orig_count = -1;
  static int orig_text_count = -1;
  static uint32_t active_dict_slot = 0;
  static int dict_logged = 0;
  static int dict_warned = 0;

  if (orig_count == -1) {
    orig_count = (int)_lw(g_profile.song_count1_addr);
    orig_text_count = (int)_lw(g_profile.dict_count_addr);
    ud_log("h_verify_files: orig_songs=%d orig_dict=%d customs=%u (free=%u KB)",
           orig_count, orig_text_count, (unsigned int)custom_man.custom_count,
           (unsigned int)(sceKernelMaxFreeMemSize() / 1024U));

    if (g_config.debug_dump) {
      ud_log_hex_words("DICT_AREA", g_profile.dict_addr - 0x10, 48);
      probe_song_info_diff(orig_count);
    }
  }

  const uint32_t custom_count = custom_man.custom_count;
  if (custom_count == 0) {
    return verify_files(param_1, param_2);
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
    return verify_files(param_1, param_2);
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

  // Relocate dictionary pointer table to a dedicated safe buffer so appending up to
  // MAX_CUSTOMS songs never overflows into adjacent game memory.
  uint8_t **dict_table = *dictionary;
  if (orig_text_count > 0 && orig_text_count <= 4096) {
    uint32_t needed_entries = (uint32_t)orig_text_count + custom_count * 2U + 16U;
    if (!g_safe_dict_table || g_safe_dict_cap < needed_entries) {
      if (g_safe_dict_table) {
        psp_free(g_safe_dict_table);
        g_safe_dict_table = NULL;
        g_safe_dict_cap = 0;
      }
      g_safe_dict_table = (uint8_t **)psp_malloc(needed_entries * sizeof(uint8_t *));
      if (g_safe_dict_table) {
        g_safe_dict_cap = needed_entries;
        ud_log("Allocated safe dictionary table: %u entries @ 0x%08X",
               (unsigned int)needed_entries, (unsigned int)g_safe_dict_table);
      }
    }
    if (g_safe_dict_table && dict_table != g_safe_dict_table) {
      memcpy(g_safe_dict_table, dict_table, (size_t)orig_text_count * sizeof(uint8_t *));
      *dictionary = g_safe_dict_table;
      dict_table = g_safe_dict_table;
    }
  }

  const SongInfo *tmpl = select_song_info_template(orig_count);
  // Resolve true base of SongInfo[] safely so appending works for ANY orig_count (0..71 DLCs!)
  uint32_t stride = (uint32_t)sizeof(SongInfo);
  uint32_t table_base = g_profile.song_info_last_addr - 111U * stride;
  SongInfo *song_info = (SongInfo *)(g_profile.song_info_last_addr);
  if (orig_count >= 1 && orig_count <= 256 && IS_VALID_USER_PTR(table_base)) {
    const SongInfo *probe = (const SongInfo *)(table_base + stride); // slot 1 ("abc")
    if (IS_VALID_USER_PTR(probe->internal_name_1) &&
        stricmp_fixed(probe->internal_name_1, "abc", 4) == 0) {
      song_info = (SongInfo *)(table_base + (uint32_t)(orig_count - 1) * stride);
    }
  }

  for (uint32_t i = 0; i < custom_count; i++) {
    // Copy selected SongInfo template into next slot
    song_info += 1;
    memcpy(song_info, tmpl, sizeof(SongInfo));

    // Ensure DLC path-mode flags if fallback template was a non-DLC entry
    uint8_t *raw = (uint8_t *)song_info;
    if ((*(uint32_t *)(raw + 0x020) & 0x0080U) == 0U) {
      *(uint32_t *)(raw + 0x020) |= 0x0180U;
      *(uint32_t *)(raw + 0x044) = 0xFFFFFFFFU;
      *(uint32_t *)(raw + 0x048) = 0xFFFFFFFFU;
      *(uint32_t *)(raw + 0x04C) = 0xFFFFFFFFU;
      *(uint32_t *)(raw + 0x050) = 0xFFFFFFFFU;
      if (*(uint32_t *)(raw + 0x108) == 0U) {
        *(uint32_t *)(raw + 0x108) = (uint32_t)g_synth_dlc_tag;
      }
      if (*(uint32_t *)(raw + 0x10C) == 0U) {
        *(uint32_t *)(raw + 0x10C) = 0x00789908U;
      }
    }

    const uint32_t dict_offset = 2 * i;
    const uint32_t dict_idx = (uint32_t)orig_text_count + dict_offset;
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
    song_info->difficulty_id = (int)(g_profile.diff_offset + (uint32_t)custom->difficulty);
    song_info->genre_id = (int)(g_profile.genre_offset + (uint32_t)custom->genre);
    song_info->era_id = (int)(g_profile.era_offset + (uint32_t)custom->era);

    TrackDifficulties track_diffs = custom->track_diffs;
    song_info->drum_diff = track_diffs.drum_diff;
    song_info->guitar_diff = track_diffs.guitar_diff;
    song_info->bass_diff = track_diffs.bass_diff;
    song_info->vocal_diff = track_diffs.vocal_diff;
    song_info->band_diff = track_diffs.band_diff;
  }

  _sw((uint32_t)orig_text_count + custom_count * 2 + 1, g_profile.dict_count_addr);
  // Add extra +1 so the game indexes custom songs properly
  _sw((uint32_t)orig_count + custom_count + 1, g_profile.song_count1_addr);
  _sw((uint32_t)orig_count + custom_count + 1, g_profile.song_count2_addr);

  return verify_files(param_1, param_2);
}

static int check_song_end(SceSize args, void *argp) {
  (void)args;
  (void)argp;

  uint32_t *game_obj_ptr = (uint32_t *)(g_profile.game_obj_ptr_addr);
  int last_tick = -1;
  int stalled_secs = 0;
  int gameplay_probed = 0;
  int active_secs = 0;

  while (g_running) {
    sceKernelDelayThread(1000000); // 1 second tick so module_stop exits promptly

    if (!g_running) {
      break;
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
  _sw(MAKE_CALL(&h_verify_files), g_profile.jal_verify_files);

  // Hook all game IoFileMgrForUser calls (sceIoOpenAsync, sceIoOpen, sceIoGetstat)
  // so 2-file CUSTOMS/ folders and 0-DLC disc0 redirection work transparently!
  install_io_vfs_hooks(stub_open_async);

  sceKernelDcacheWritebackInvalidateAll();
  sceKernelIcacheInvalidateAll();
  ud_log("Applied all patches successfully for %s (%s)", g_profile.game_id, g_profile.name);

  probe_force_end_xrefs();

  init_custom_manager(&custom_man);
  discover_customs(&custom_man);

  if (g_config.auto_end_song) {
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
  if (argc > 0 && argp != NULL) {
    const char *raw = (const char *)argp;
    if (raw[0] != '\0') {
      size_t len = strlen(raw);
      if (len < sizeof(g_plugin_dir) - 1 && raw[len - 1] == '/') {
        strncpy(g_plugin_dir, raw, sizeof(g_plugin_dir) - 1);
        g_plugin_dir[sizeof(g_plugin_dir) - 1] = '\0';
      } else {
        extract_dir_from_path(raw, g_plugin_dir, sizeof(g_plugin_dir));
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
    g_safe_dict_cap = 0;
  }
  return 0;
}
