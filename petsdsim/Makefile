# petsdsim - petSD+ (unveraenderte NODISKEMU-Firmware, ATmega1284P) in simavr
# am simlink-IEEE-Bus, mit Bedienfeld (psdpanel).
#
#   make                      libpsdnode.a (Knoten, psdnode.h) und petsdsim
#   make SIMLINK_DIR=...      simlink aus VICE-LRE-SIMLINK (src/simlink)
#   make test                 Interrupt-Korrektur des simavr pruefen
#
# Windows: in der MSYS2-Shell UCRT64 genauso (make CC=gcc), Pakete
#   mingw-w64-ucrt-x86_64-{toolchain,libelf,avr-gcc,avr-binutils,avr-libc,rust,pkgconf}, make.
# Voraussetzungen:
#   - simavr-Quellen (Fork MacGyver4B/simavr): git submodule update --init simavr
#     (zum Bauen braucht simavr die avr-libc-Header, also die AVR-Toolchain:
#      Linux: gcc-avr avr-libc, macOS: brew tap osx-cross/avr && brew install avr-gcc)
#   - libelf (Linux: libelf-dev, macOS: brew install libelf)
#   - psdpanel wird bei Bedarf mit cargo gebaut
# Das simavr der Distribution (1.6) wird nicht mehr unterstuetzt: ihm fehlt
# die Interrupt-Korrektur des Forks (make test zeigt es).
SIMLINK_DIR ?= ../vice-simlink/vice/src/simlink
PANEL       ?= ../psdpanel/target/release/libpsdpanel.a
SIMAVR_DIR  ?= ../simavr/simavr
UNAME       := $(shell uname -s)
BREW        := $(shell brew --prefix 2>/dev/null)

SIMAVR_OBJ    := $(SIMAVR_DIR)/obj-$(shell $(CC) -dumpmachine)
SIMAVR_LIB    := $(SIMAVR_OBJ)/libsimavr.a
SIMAVR_CFLAGS := -I$(SIMAVR_DIR)/sim -I$(SIMAVR_DIR)
SIMAVR_LIBS   := $(SIMAVR_LIB)
SIMAVR_REV    := $(shell git -C $(SIMAVR_DIR) describe --always --dirty 2>/dev/null || echo unbekannt)

CFLAGS ?= -O2
CFLAGS += -std=c11 -Wall -I$(SIMLINK_DIR) $(SIMAVR_CFLAGS) \
          $(if $(BREW),-I$(BREW)/include)
LIBS    = $(PANEL) $(SIMAVR_LIBS) $(if $(BREW),-L$(BREW)/lib) -lelf -lpthread -lm
ifeq ($(UNAME),Linux)
  LIBS += -ldl -lrt
endif
ifeq ($(UNAME),Darwin)
  LIBS += -framework CoreFoundation -framework Security
endif
# Windows (MSYS2 MINGW64): statisch, damit petsdsim.exe ohne DLLs laeuft;
# dazu die Systembibliotheken, die die Rust-Bibliothek psdpanel braucht
ifneq ($(filter MINGW% MSYS%,$(UNAME)),)
  LIBS += -lws2_32 -luserenv -lbcrypt -lntdll -ladvapi32 -lkernel32 -ldbghelp -lsynchronization
  LDFLAGS += -static
endif

all: petsdsim libpsdnode.a

.PHONY: all

# Knoten als Bibliothek (psdnode.h): psdnode.c + blkdev.c; dazu beim Linken
# libsimavr.a, libpsdpanel.a (bzw. aus Rust die Kiste psdpanel) und libelf
libpsdnode.a: psdnode.o blkdev.o
	$(AR) rcs $@ $^

psdnode.o: psdnode.c psdnode.h ../blkdev.h $(SIMAVR_LIB)
	$(CC) $(CFLAGS) -DPSDNODE_SIMAVR='"$(SIMAVR_REV)"' -c -o $@ psdnode.c

blkdev.o: ../blkdev.c ../blkdev.h
	$(CC) $(CFLAGS) -c -o $@ ../blkdev.c

petsdsim: petsdsim.c psdnode.h buscap.c buscap.h libpsdnode.a $(SIMLINK_DIR)/simlink.c $(PANEL) $(SIMAVR_LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ petsdsim.c buscap.c $(SIMLINK_DIR)/simlink.c libpsdnode.a $(LIBS)

# simavr seriell bauen: parallel faellt die Kern-Konfiguration aus der Reihe.
# simavr baut mit -Werror; neuere GCC melden in simavr-Quellen Warnungen,
# die keine Fehler sind - diese Arten daher nicht als Fehler werten.
SIMAVR_NOERR = -Wno-error=array-bounds -Wno-error=stringop-overflow \
               -Wno-error=stringop-truncation -Wno-error=format-truncation \
               -Wno-error=dangling-pointer -Wno-error=use-after-free
$(SIMAVR_OBJ)/libsimavr.a:
	CFLAGS="$(SIMAVR_NOERR)" $(MAKE) -j1 -C $(SIMAVR_DIR) libsimavr

$(PANEL):
	cd ../psdpanel && cargo build --release

# Test: simavr muss einen Interrupt ausloesen, der bei schon gesetztem Flag
# freigegeben wird, und EIFR per 1 loeschen (Fork MacGyver4B/simavr; das
# simavr der Distribution kann das nicht)
# und die Knoten-Schnittstelle (psdnode.h): Konsole, Reset, Kopplung, zwei Knoten
test: test/inttest test/intfw.elf test/nodetest test/nodefw.elf test/nodefw-tag.elf
	test/inttest test/intfw.elf
	@head -c 1048576 /dev/zero > test/node.img
	test/nodetest test/nodefw.elf test/nodefw-tag.elf test/node.img

test/nodefw.elf: test/nodefw.c
	avr-gcc -mmcu=atmega1284p -Os -o $@ $<

test/nodefw-tag.elf: test/nodefw.c
	avr-gcc -mmcu=atmega1284p -Os -DTAG -I$(SIMAVR_DIR)/sim/avr -o $@ $<

test/nodetest: test/nodetest.c psdnode.h libpsdnode.a $(PANEL) $(SIMAVR_LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ test/nodetest.c libpsdnode.a $(LIBS)

test/intfw.elf: test/intfw.c
	avr-gcc -mmcu=atmega1284p -Os -o $@ $<

test/inttest: test/inttest.c $(SIMAVR_LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ test/inttest.c $(SIMAVR_LIBS) $(if $(BREW),-L$(BREW)/lib) -lelf -lm $(if $(filter Linux,$(UNAME)),-ldl)

.PHONY: test

clean:
	rm -f petsdsim libpsdnode.a psdnode.o blkdev.o test/inttest test/intfw.elf test/nodetest test/nodefw.elf test/nodefw-tag.elf test/node.img

distclean: clean
	-$(MAKE) -C $(SIMAVR_DIR) clean

.PHONY: clean distclean
