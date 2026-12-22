#ifndef MEM_MACROS_H
#define MEM_MACROS_H

#define UD_VERSION_STR "2.3.0-fork"

#define MAX_CUSTOMS 64 // Maximum number of custom songs allowed
#define MAX_UI_SOLOS 4 // Engine UI solo buffer holds at most 4 start/end slots per track

/* Maximum number of characters associated with any custom song attribute.
 * This goes for filename, artist name, song display name, etc. */
#define MAX_CUSTOM_LEN 48
#define MAX_FILE_PATH_LEN 256

/* PSP user-space RAM bounds (covers both 32MB PSP-1000 and 64MB PSP-2000/3000/Go/PPSSPP) */
#define PSP_USER_MEM_START 0x08800000U
#define PSP_USER_MEM_END   0x0C000000U
#define IS_VALID_USER_PTR(p) (((unsigned int)(p) >= PSP_USER_MEM_START) && ((unsigned int)(p) < PSP_USER_MEM_END))

/* ALLEGREX MACROS */
#define JAL_OPCODE 0x0C000000U
#define J_OPCODE   0x08000000U

#define MAKE_CALL(f) (JAL_OPCODE | (((unsigned int)(f) >> 2) & 0x03FFFFFFU))
#define MAKE_JUMP(f) (J_OPCODE   | (((unsigned int)(f) >> 2) & 0x03FFFFFFU))
#define JUMP_TARGET(i) (0x08000000U | (((unsigned int)(i) & 0x03FFFFFFU) << 2))

#endif
