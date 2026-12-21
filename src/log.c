#include "log.h"
#include "common.h"

#include <pspuser.h>
#include <stdarg.h>
#include <string.h>

static char g_log_path[MAX_FILE_PATH_LEN];
static int g_file_log_enabled = 0;

static int append_char(char *buf, int pos, int max_len, char c) {
  if (pos < max_len - 1) {
    buf[pos++] = c;
  }
  return pos;
}

static int append_str(char *buf, int pos, int max_len, const char *s) {
  if (!s) s = "(null)";
  while (*s && pos < max_len - 1) {
    buf[pos++] = *s++;
  }
  return pos;
}

static int append_uint(char *buf, int pos, int max_len, unsigned int val,
                       int base, int upper, int min_width, char pad_char) {
  char tmp[16];
  const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
  int n = 0;
  if (val == 0) {
    tmp[n++] = '0';
  } else {
    while (val > 0 && n < (int)sizeof(tmp)) {
      tmp[n++] = digits[val % (unsigned int)base];
      val /= (unsigned int)base;
    }
  }
  while (n < min_width) {
    pos = append_char(buf, pos, max_len, pad_char);
    min_width--;
  }
  while (n > 0) {
    pos = append_char(buf, pos, max_len, tmp[--n]);
  }
  return pos;
}

static int mini_vsnprintf(char *buf, int max_len, const char *fmt, va_list ap) {
  int pos = 0;
  if (!buf || max_len <= 0 || !fmt) return 0;

  while (*fmt && pos < max_len - 1) {
    if (*fmt != '%') {
      buf[pos++] = *fmt++;
      continue;
    }
    fmt++;
    char pad = ' ';
    int width = 0;
    if (*fmt == '0') {
      pad = '0';
      fmt++;
    }
    while (*fmt >= '0' && *fmt <= '9') {
      width = width * 10 + (*fmt - '0');
      fmt++;
    }
    // Optional length modifier 'l'
    if (*fmt == 'l') fmt++;

    switch (*fmt) {
      case 's': {
        const char *s = va_arg(ap, const char *);
        pos = append_str(buf, pos, max_len, s);
        break;
      }
      case 'd':
      case 'i': {
        int v = va_arg(ap, int);
        unsigned int uv;
        if (v < 0) {
          pos = append_char(buf, pos, max_len, '-');
          uv = (unsigned int)(-(v + 1)) + 1U;
          if (width > 0) width--;
        } else {
          uv = (unsigned int)v;
        }
        pos = append_uint(buf, pos, max_len, uv, 10, 0, width, pad);
        break;
      }
      case 'u': {
        unsigned int uv = va_arg(ap, unsigned int);
        pos = append_uint(buf, pos, max_len, uv, 10, 0, width, pad);
        break;
      }
      case 'x': {
        unsigned int uv = va_arg(ap, unsigned int);
        pos = append_uint(buf, pos, max_len, uv, 16, 0, width, pad);
        break;
      }
      case 'X': {
        unsigned int uv = va_arg(ap, unsigned int);
        pos = append_uint(buf, pos, max_len, uv, 16, 1, width, pad);
        break;
      }
      case 'c': {
        char c = (char)va_arg(ap, int);
        pos = append_char(buf, pos, max_len, c);
        break;
      }
      case '%':
        pos = append_char(buf, pos, max_len, '%');
        break;
      default:
        pos = append_char(buf, pos, max_len, '%');
        if (*fmt) pos = append_char(buf, pos, max_len, *fmt);
        break;
    }
    if (*fmt) fmt++;
  }
  buf[pos] = '\0';
  return pos;
}

void ud_log_init(const char *plugin_dir, int enable_file_log) {
  g_file_log_enabled = 0;
  g_log_path[0] = '\0';

  if (!enable_file_log || !plugin_dir || plugin_dir[0] == '\0') {
    return;
  }

  size_t dir_len = strlen(plugin_dir);
  if (dir_len + 24 >= sizeof(g_log_path)) {
    return;
  }

  strcpy(g_log_path, plugin_dir);
  if (g_log_path[dir_len - 1] != '/') {
    strcat(g_log_path, "/");
  }
  strcat(g_log_path, "UnpluggedDeluxe.log");

  SceUID fd = sceIoOpen(g_log_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
  if (fd >= 0) {
    g_file_log_enabled = 1;
    sceIoClose(fd);
  }
}

void ud_log(const char *fmt, ...) {
  char buf[384];
  va_list args;
  va_start(args, fmt);
  int len = mini_vsnprintf(buf, (int)sizeof(buf) - 2, fmt, args);
  va_end(args);

  if (len <= 0) {
    return;
  }
  if (buf[len - 1] != '\n') {
    buf[len++] = '\n';
    buf[len] = '\0';
  }

  sceKernelPrintf("[UD] %s", buf);

  if (g_file_log_enabled && g_log_path[0] != '\0') {
    SceUID fd = sceIoOpen(g_log_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
    if (fd >= 0) {
      sceIoWrite(fd, buf, len);
      sceIoClose(fd);
    }
  }
}

void ud_log_hex_words(const char *label, uint32_t start_addr, int count) {
  if (!IS_VALID_USER_PTR(start_addr) || count <= 0) {
    return;
  }
  ud_log("--- Dump %s @ 0x%08X (%d words) ---", label, (unsigned int)start_addr, count);
  for (int i = 0; i < count; i += 4) {
    uint32_t a = start_addr + (uint32_t)(i * 4);
    uint32_t w0 = (i + 0 < count) ? *(volatile uint32_t *)(a + 0) : 0;
    uint32_t w1 = (i + 1 < count) ? *(volatile uint32_t *)(a + 4) : 0;
    uint32_t w2 = (i + 2 < count) ? *(volatile uint32_t *)(a + 8) : 0;
    uint32_t w3 = (i + 3 < count) ? *(volatile uint32_t *)(a + 12) : 0;
    ud_log("  %08X: %08X %08X %08X %08X",
           (unsigned int)a, (unsigned int)w0, (unsigned int)w1,
           (unsigned int)w2, (unsigned int)w3);
  }
}
