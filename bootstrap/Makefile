TARGET = ../build/UDBootstrap

OBJS = src/main.o \
	src/exports.o

CFLAGS = -Os -ffunction-sections -fdata-sections -G0 -Wall -fno-pic -mno-check-zero-division -std=c99
ASFLAGS = $(CFLAGS)

PSP_FW_VERSION = 660
USE_KERNEL_LIBC = 1
USE_KERNEL_LIBS = 1

BUILD_PRX = 1
PRX_EXPORTS = exports.exp

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build_prx.mak
