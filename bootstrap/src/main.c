#include <pspsdk.h>
#include <pspkernel.h>
#include <pspmodulemgr_kernel.h>
#include <psploadcore.h>
#include <pspthreadman.h>
#include <pspiofilemgr.h>
#include <psputilsforkernel.h>
#include <pspctrl.h>

PSP_MODULE_INFO("UDBootstrap", PSP_MODULE_KERNEL, 2, 5);
PSP_NO_CREATE_MAIN_THREAD();

static char g_plugin_dir[256];
static char g_log_path[256];
static volatile int g_boot_running = 1;
static SceUID g_boot_thid = -1;
static SceUID g_ipc_uid = -1;
static volatile unsigned int *g_ipc = NULL;

static int k_strlen(const char *s) {
  int n = 0;
  if (!s) return 0;
  while (s[n]) n++;
  return n;
}

static void k_strcpy(char *dst, const char *src, int max_len) {
  if (!dst || max_len <= 0) return;
  int i = 0;
  if (src) {
    while (src[i] && i < max_len - 1) {
      dst[i] = src[i];
      i++;
    }
  }
  dst[i] = '\0';
}

static void k_strcat(char *dst, const char *src, int max_len) {
  if (!dst || !src || max_len <= 0) return;
  int len = k_strlen(dst);
  int i = 0;
  while (src[i] && (len + i) < max_len - 1) {
    dst[len + i] = src[i];
    i++;
  }
  dst[len + i] = '\0';
}

static void k_memset(void *dst, unsigned char val, int len) {
  unsigned char *p = (unsigned char *)dst;
  for (int i = 0; i < len; i++) {
    p[i] = val;
  }
}

static void k_hex32(unsigned int v, char *out) {
  static const char hex[] = "0123456789ABCDEF";
  out[0] = '0';
  out[1] = 'x';
  for (int i = 0; i < 8; i++) {
    out[2 + i] = hex[(v >> (28 - i * 4)) & 0xF];
  }
  out[10] = '\0';
}

static void k_log_reset(void) {
  if (g_log_path[0] == '\0') return;
  SceUID fd = sceIoOpen(g_log_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
  if (fd >= 0) {
    sceIoClose(fd);
  }
}

static void k_log_str(const char *msg) {
  if (!msg) return;
  Kprintf("[UDBootstrap] %s", msg);
  if (g_log_path[0] == '\0') return;
  SceUID fd = sceIoOpen(g_log_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
  if (fd >= 0) {
    sceIoWrite(fd, msg, k_strlen(msg));
    sceIoClose(fd);
  }
}

static void k_log_pair(const char *prefix, const char *val) {
  char line[320];
  k_strcpy(line, prefix, sizeof(line));
  k_strcat(line, val, sizeof(line));
  k_strcat(line, "\n", sizeof(line));
  k_log_str(line);
}

static void k_log_hex(const char *prefix, unsigned int val) {
  char h[16];
  k_hex32(val, h);
  k_log_pair(prefix, h);
}

static int load_and_start_user_prx_ex(const char *prx_path, const char *arg_dir, int attach_ipc) {
  SceKernelLMOption opt;
  k_memset(&opt, 0, (int)sizeof(opt));
  opt.size = sizeof(opt);
  opt.mpidtext = PSP_MEMORY_PARTITION_USER;
  opt.mpiddata = PSP_MEMORY_PARTITION_USER;
  // Load at top (High) of user RAM so we do not fragment the game's low-memory heap
  opt.position = PSP_SMEM_High;
  opt.access = 1;

  k_log_pair("Loading user PRX: ", prx_path);
  SceUID modid = sceKernelLoadModule(prx_path, 0, &opt);
  if (modid < 0) {
    k_log_hex("  Load failed err=", (unsigned int)modid);
    return modid;
  }

  // Pass plugin_dir plus optional "|0xXXXXXXXX" user-RAM IPC pointer for hardware NOTE button
  char start_arg[300];
  k_strcpy(start_arg, arg_dir, sizeof(start_arg));
  if (attach_ipc && g_ipc != NULL) {
    char hex_ptr[16];
    k_hex32((unsigned int)g_ipc, hex_ptr);
    k_strcat(start_arg, "|", sizeof(start_arg));
    k_strcat(start_arg, hex_ptr, sizeof(start_arg));
  }

  int status = 0;
  SceSize arg_len = (SceSize)(k_strlen(start_arg) + 1);
  int ret = sceKernelStartModule(modid, arg_len, (void *)start_arg, &status, NULL);
  if (ret < 0) {
    k_log_hex("  Start failed err=", (unsigned int)ret);
    sceKernelUnloadModule(modid);
    return ret;
  }

  k_log_hex("  Started OK modid=", (unsigned int)modid);
  return modid;
}

static int load_and_start_user_prx(const char *prx_path, const char *arg_dir) {
  return load_and_start_user_prx_ex(prx_path, arg_dir, 1);
}

static int k_file_exists(const char *path) {
  SceIoStat st;
  k_memset(&st, 0, (int)sizeof(st));
  return sceIoGetstat(path, &st) >= 0;
}

static int bootstrap_thread(SceSize args, void *argp) {
  (void)args;
  (void)argp;

  k_log_reset();
  k_log_str("=== UDBootstrap v2.7.0-fork ===\n");
  k_log_pair("Plugin dir: ", g_plugin_dir);

  // Wait politely (10ms interval, up to 15s) for Rock Band Unplugged main module.
  // Never spin at 1us priority 16 and never hang forever if loaded on another game.
  SceModule *mod = NULL;
  for (int attempt = 0; attempt < 1500; attempt++) {
    mod = (SceModule *)sceKernelFindModuleByName("\"rockband\"");
    if (mod != NULL) {
      break;
    }
    sceKernelDelayThread(10000);
  }

  if (mod == NULL) {
    k_log_str("Timeout: \"rockband\" module not detected. Exiting safely.\n");
    return sceKernelExitDeleteThread(0);
  }

  k_log_str("Found \"rockband\" module. Waiting for game/NoDRM init settle...\n");
  // Give EBOOT relocation and nploader_mod / ARK NoDRM hooks 50ms to finish cleanly
  sceKernelDelayThread(50000);

  // Allocate a tiny 64-byte user-RAM IPC mailbox so kernel mode can forward hardware
  // PSP_CTRL_NOTE (music note button) presses to the user PRX cleanly.
  g_ipc_uid = sceKernelAllocPartitionMemory(PSP_MEMORY_PARTITION_USER, "UD_IPC", PSP_SMEM_High, 64, NULL);
  if (g_ipc_uid >= 0) {
    g_ipc = (volatile unsigned int *)sceKernelGetBlockHeadAddr(g_ipc_uid);
    if (g_ipc) {
      g_ipc[0] = 0x55444950U; // "UDIP" magic
      g_ipc[1] = 0U;          // NOTE button press counter
      sceKernelDcacheWritebackRange((const void *)g_ipc, 64);
    }
  }

  // Try loading UnpluggedDeluxe.prx from our own directory first
  char prx_path[256];
  k_strcpy(prx_path, g_plugin_dir, sizeof(prx_path));
  k_strcat(prx_path, "UnpluggedDeluxe.prx", sizeof(prx_path));

  int res = load_and_start_user_prx(prx_path, g_plugin_dir);
  if (res < 0) {
    static const char *fallbacks[] = {
      "ms0:/SEPLUGINS/UnpluggedDeluxe/UnpluggedDeluxe.prx",
      "ms0:/SEPLUGINS/UnpluggedDeluxe.prx",
      "ef0:/SEPLUGINS/UnpluggedDeluxe/UnpluggedDeluxe.prx",
      "ef0:/SEPLUGINS/UnpluggedDeluxe.prx"
    };
    static const char *fallback_dirs[] = {
      "ms0:/SEPLUGINS/UnpluggedDeluxe/",
      "ms0:/SEPLUGINS/",
      "ef0:/SEPLUGINS/UnpluggedDeluxe/",
      "ef0:/SEPLUGINS/"
    };
    for (int i = 0; i < 4; i++) {
      res = load_and_start_user_prx(fallbacks[i], fallback_dirs[i]);
      if (res >= 0) {
        break;
      }
    }
  }

  if (res < 0) {
    k_log_hex("ERROR: Could not load UnpluggedDeluxe.prx, last err=", (unsigned int)res);
    return sceKernelExitDeleteThread(0);
  }

  // Optionally auto-load companion rbmulti.prx (multiplayer plugin) immediately after UnpluggedDeluxe
  // so it can reserve user RAM for pspnet_inet before RBU allocates its full game heap.
  {
    char rbm_local[256];
    k_strcpy(rbm_local, g_plugin_dir, sizeof(rbm_local));
    k_strcat(rbm_local, "rbmulti.prx", sizeof(rbm_local));
    const char *rbm_paths[5] = {
      rbm_local,
      "ms0:/SEPLUGINS/rbmulti/rbmulti.prx",
      "ms0:/SEPLUGINS/UnpluggedDeluxe/rbmulti.prx",
      "ef0:/SEPLUGINS/rbmulti/rbmulti.prx",
      "ef0:/SEPLUGINS/UnpluggedDeluxe/rbmulti.prx"
    };
    const char *rbm_dirs[5] = {
      g_plugin_dir,
      "ms0:/SEPLUGINS/rbmulti/",
      "ms0:/SEPLUGINS/UnpluggedDeluxe/",
      "ef0:/SEPLUGINS/rbmulti/",
      "ef0:/SEPLUGINS/UnpluggedDeluxe/"
    };
    int rbm_loaded = 0;
    for (int i = 0; i < 5; i++) {
      if (k_file_exists(rbm_paths[i])) {
        if (load_and_start_user_prx_ex(rbm_paths[i], rbm_dirs[i], 0) >= 0) {
          rbm_loaded = 1;
        }
        break;
      }
    }
    if (!rbm_loaded) {
      k_log_str("rbmulti.prx not found (optional multiplayer plugin skipped).\n");
    }
  }

  // Lightweight kernel watcher for the Music Note (♪) hardware button (PSP_CTRL_NOTE)
  if (g_ipc != NULL) {
    int prev_note = 0;
    SceCtrlData pad;
    while (g_boot_running) {
      sceKernelDelayThread(50000);
      if (!g_boot_running) break;
      if (sceCtrlPeekBufferPositive(&pad, 1) > 0) {
        int cur_note = (pad.Buttons & PSP_CTRL_NOTE) ? 1 : 0;
        if (cur_note && !prev_note) {
          g_ipc[1] = g_ipc[1] + 1U;
          sceKernelDcacheWritebackRange((const void *)g_ipc, 64);
        }
        prev_note = cur_note;
      }
    }
  }

  return sceKernelExitDeleteThread(0);
}

int module_start(SceSize args, void *argp) {
  k_memset(g_plugin_dir, 0, (int)sizeof(g_plugin_dir));
  k_memset(g_log_path, 0, (int)sizeof(g_log_path));

  if (args > 0 && argp != NULL) {
    k_strcpy(g_plugin_dir, (const char *)argp, sizeof(g_plugin_dir));
    // Trim filename after last '/'
    int last_slash = -1;
    for (int i = 0; g_plugin_dir[i] != '\0'; i++) {
      if (g_plugin_dir[i] == '/') {
        last_slash = i;
      }
    }
    if (last_slash >= 0) {
      g_plugin_dir[last_slash + 1] = '\0';
    } else {
      g_plugin_dir[0] = '\0';
    }
  }

  if (g_plugin_dir[0] == '\0') {
    k_strcpy(g_plugin_dir, "ms0:/SEPLUGINS/UnpluggedDeluxe/", sizeof(g_plugin_dir));
  }

  k_strcpy(g_log_path, g_plugin_dir, sizeof(g_log_path));
  k_strcat(g_log_path, "UDBootstrap.log", sizeof(g_log_path));

  g_boot_thid = sceKernelCreateThread("ud_bootstrap", bootstrap_thread, 0x30, 0x1000, 0, NULL);
  if (g_boot_thid >= 0) {
    sceKernelStartThread(g_boot_thid, 0, NULL);
  }

  return 0;
}

int module_stop(SceSize args, void *argp) {
  (void)args;
  (void)argp;
  g_boot_running = 0;
  if (g_boot_thid >= 0) {
    sceKernelWaitThreadEnd(g_boot_thid, NULL);
    g_boot_thid = -1;
  }
  if (g_ipc_uid >= 0) {
    sceKernelFreePartitionMemory(g_ipc_uid);
    g_ipc_uid = -1;
    g_ipc = NULL;
  }
  return 0;
}
