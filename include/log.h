#ifndef UD_LOG_H
#define UD_LOG_H

#include <stdint.h>

void ud_log_init(const char *plugin_dir, int enable_file_log);
void ud_log(const char *fmt, ...);
void ud_log_hex_words(const char *label, uint32_t start_addr, int count);

#endif
