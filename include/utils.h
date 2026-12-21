#ifndef UTILS_H
#define UTILS_H

#include "annotations.h"
#include <stddef.h>

const char *get_dlc_directory(void);
void init_dlc_directory(const char *plugin_dir, const char *game_id, const char *override_dir);

int create_custom_path(char const *custom_name, _out_ char *output);
int extract_custom_name(char *filepath, _out_ char *custom_name);

void to_upper_str(_inout_ char *string);
void to_lower_str(_inout_ char *string);
int stricmp_fixed(const char *a, const char *b, size_t len);
void extract_dir_from_path(const char *full_path, char *out_dir, size_t out_size);

#endif
