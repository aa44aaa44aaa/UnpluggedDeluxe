# Plugin PRX de PPSSPP: multijugador ad-hoc para Rock Band Unplugged (ULES01243).
# Compilar dentro del contenedor pspdev:  podman run --rm --network=none -v "$PWD":/src -w /src docker.io/pspdev/pspdev:latest make
PSPSDK := $(shell psp-config --pspsdk-path)
CC      = psp-gcc
TARGET  = rbmulti
OBJS    = src/main.o src/util.o src/hooks.o src/net.o src/ui.o src/mp.o src/custom.o src/practice_audio.o src/thunk.o src/exports.o

CFLAGS  = -O2 -G0 -Wall -Wno-unused-function -fno-builtin -ffreestanding -fno-strict-aliasing \
          -I$(PSPSDK)/include -Isrc -D_PSP_FW_VERSION=660
LDFLAGS = -specs=$(PSPSDK)/lib/prxspecs -Wl,-q,-T$(PSPSDK)/lib/linkfile.prx -nostartfiles -nostdlib \
          -L$(PSPSDK)/lib -Wl,-zmax-page-size=128
LIBS    = -lpspnet_apctl -lpspnet_inet -lpspnet -lpsputility -lpspwlan -lpspatrac3 -lpspge -lpspdisplay -lpspctrl -lpspuser -lgcc

all: $(TARGET).prx

$(TARGET).elf: $(OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(LIBS) -o $@
	psp-fixup-imports $@

%.prx: %.elf
	psp-prxgen $< $@

src/exports.c: src/exports.exp
	psp-build-exports -b $< > $@

src/%.o: src/%.c $(wildcard src/*.h) $(wildcard src/*.inc)
	$(CC) $(CFLAGS) -c $< -o $@

src/%.o: src/%.S
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET).elf $(TARGET).prx src/exports.c
