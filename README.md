# Simulating petSD+ and petSD2 with a PET in VICE

This repository lets you run the drive firmware on your PC, connected to a
simulated PET (xpet from VICE) over a simulated IEEE-488 bus, with the
front panel (20×4 LCD, PREV/NEXT/SELECT buttons, BUSY and DIRTY LEDs) in
your web browser:

| Drive | Firmware | Simulator |
| --- | --- | --- |
| petSD+ (original, ATmega1284P) | `firmware/NODISKEMU-petSD+.elf` (prebuilt, PETSD2A) or any NODISKEMU `.elf` for the petSD+, unchanged | `petsdsim` (simavr, cycle-exact at 16 MHz, 8 MHz in IEC mode, as on the board) |
| petSD2 (RP2350 / Pico 2 on the DIP40 adapter) | `firmware/petsd2-dip40-emu.bin` (prebuilt, PETSD2P) | `psd2sim` (picoem) |

Both use the same front-panel model (`psdpanel`: HD44780 LCD, ATtiny25 for
contrast/brightness, DS3231 clock, button ladder), so the two firmwares can
be compared screen by screen. The SD card is an image file (MBR + FAT),
D64/D80/D81/D82 images on it work as on the real card.

## Quick start

```
python3 petsd-sim.py --new-sd mycard.img                  # empty 64 MB card
python3 petsd-sim.py --avr --sd mycard.img                # petSD+ (firmware/)
python3 petsd-sim.py --avr NODISKEMU.elf --sd mycard.img  # petSD+, own build
python3 petsd-sim.py --pico --sd mycard.img               # petSD2
```

The PET window opens, the panel at <http://localhost:8488/> (also opened
automatically). On the PET: `directory u11`, `dload"name",u11` and so on —
**the drive is device 11**, as a petSD+ with a fresh EEPROM. Change it in the
menu or with `print#15,"u0>"chr$(8)` and it stays: settings are kept in an
EEPROM file next to the card (`mycard.eep`).

### A real USB stick or SD card as the card

Instead of an image file the drive can use a real medium: a USB stick or an
SD card in a USB reader.

    python3 petsd-sim.py --list-drives
    python3 petsd-sim.py --avr --sd PETSD2

Only removable media up to 32 GB are listed at all (Windows: drive type
"Removable", the size of the whole disk counts). One of them can be used
if it is FAT formatted and its volume name starts with `PETSD` (any case;
rename it in Explorer, e.g. `PETSD`, `PETSD2`, `PETSD-GAME`). `--sd` chooses
it by 5 to 9 characters: the start of its volume name or of its volume
serial (`1A2B-3C4D`, as shown by `--list-drives` and by `vol G:`). Exactly
one medium must match, otherwise nothing is touched. Sticks cloned at the
factory may share a serial; `--new-id G:` (Linux: `--new-id /dev/sdb`) gives
one a new random serial after asking. The EEPROM settings are kept next to
the launcher as `usb-<serial>.eep`.

Windows needs administrator rights for raw disk access; the launcher asks
for them and continues in a new console window. While the simulation runs
the medium is locked and disappears from Explorer; close the simulation
before pulling it. A medium pulled during the simulation is noticed within
half a second: the drive reports it, opens its card-detect switch and the
card stops answering (the PET gets a read error); restart the simulation to
use it again. Linux: the medium must not be mounted, and you need write
access to the device (`sudo` or group `disk`).

The green BUSY LED is lit while channels are open, the red DIRTY LED shows
unwritten data or blinks on an error, as on the board. While the PET
accesses a drive, the `#` in front of its address on the status screen
becomes a full block, until 1 s after the last access (firmware of this branch; the official NODISKEMU
shows it normally).

Panel: click the buttons, or use ←/→/Enter on the page (PREV/NEXT/SELECT).
Press SELECT for the menu, as on the real drive.

The drive needs about 6 seconds after start until it answers (SD card and
display initialisation, the logo); the PET is ready earlier. A command typed
right away gives `?DEVICE NOT PRESENT`, just as on real hardware switched on
together with the PET.

Options: `--model 4032` (PET model, default 8032), `--port 8490`,
`--no-browser`, `--eeprom file`, `--vcd DIR` (bus captures, see below), and
anything after `--` goes to xpet, e.g. `-- -warp`.

## Putting files on the card image

The image is a normal FAT16 disk with one partition starting at 1 MB:

- Linux / WSL: `mcopy -i mycard.img@@1M game.d64 prog.prg ::/` (mtools)
- macOS: `hdiutil attach mycard.img` mounts it in Finder; or mtools from
  Homebrew (`brew install mtools`) with the same command as Linux
- Windows: WSL with mtools, or OSFMount

An image of a real card (`dd`, Win32 Disk Imager) works as well.

## Test programs on the PET

- **The error channel needs a program.** `INPUT#` and `GET#` are not allowed in
  direct mode (`?ILLEGAL DIRECT`), so every read of channel 15 goes into a
  program with line numbers (`10 OPEN15,11,15:INPUT#15,A,B$:PRINTA;B$`), put on
  the card with petcat and started with `LOAD"...",11` and `RUN`.
- The version message (73) only stands after power-on or a reset; after any
  other command the channel says `00, OK`. Send `UI` first:
  `10 OPEN15,11,15,"UI":INPUT#15,A,B$:PRINTA;B$`.
- The drive needs about 6 s (5 s start screen) before it answers: start the
  key buffer with `FORI=1TO9000:NEXT`.
- On the 8032 the screen is in lower case mode: type in lower case.
- `-screenexit` ends the simulation right after the `#end` status line; print
  files are written to the card 2 s after the last byte, so wait before it.

## Building

Short way on Debian/Ubuntu (also for an empty cloud machine): `./setup-umgebung.sh`
installs the packages, clones and builds VICE-LRE-SIMLINK (headless), the
Pico SDK 2.1.1, psdpanel, psd2sim and petsdsim, and creates the test data in
`/tmp/psd`. Each step is skipped when its result already exists; the script
header lists the steps and variables. The manual way:

You need: Python 3, Rust (`rustup`), a C compiler, for the petSD+ the AVR
toolchain (simavr is built from the bundled sources and needs the avr-libc
headers), and for the PET the VICE
fork **VICE-LRE-SIMLINK** (<https://github.com/MacGyver4B/VICE-LRE-SIMLINK>,
branch `all-in-one`, the fork's permanent working branch), which adds the
`-ieeesimlink` bus. Clone it into this
repository so the build finds `simlink.c` and `xpet`. The firmware sources
(NODISKEMU-pico) are only needed to build your own firmware or `ximgtest`:

```
git clone --recursive https://github.com/MacGyver4B/petsd-sim.git
cd petsd-sim
git clone -b all-in-one https://github.com/MacGyver4B/VICE-LRE-SIMLINK.git vice-simlink
git clone -b petsd2-1.3.2 https://github.com/MacGyver4B/NODISKEMU-pico.git   # optional
```

(Cloned without `--recursive`? `git submodule update --init simavr`.)
Both clones are ignored by git; other places can be given with
`SIMLINK_DIR=...` (make) and `NDE=...` (scripts, ximgtest).

Build xpet in `vice-simlink/vice` as described in its README (the
launcher finds `vice/src/xpet` there; an installed xpet from this fork in
your PATH, or `--xpet path`, works too). Run the full `make` there: `make -C
src xpet` alone misses `libsimlink.a`. On Debian/Raspberry Pi OS configure
also needs `libevdev-dev`. Then:

```
(cd psdpanel && cargo build --release)     # front panel, used by both
(cd psd2sim  && cargo build --release)     # petSD2 simulator
(cd petsdsim && make)                      # petSD+ simulator + libpsdnode.a, builds simavr first
```

petsdsim uses simavr from the submodule `simavr`: the fork
MacGyver4B/simavr, branch `fix-enable-raised` (current simavr plus a fix:
on a real AVR an interrupt that is enabled while its flag is already set
fires at once, e.g. ATN during the few cycles in which the firmware has
INT0 off; simavr lost it, and writing 1 to EIFR set the flag instead of
clearing it). After pulling: `git submodule sync && git submodule update`.
To build it you
need the AVR toolchain and libelf: Debian/Ubuntu/Raspberry Pi OS
`apt install gcc-avr avr-libc libelf-dev`; macOS `brew tap osx-cross/avr &&
brew install avr-gcc libelf`. The simavr of your distribution (1.6) is no
longer supported: it lacks the interrupt fix above.

The petSD+ itself is a library, `petsdsim/libpsdnode.a` with the interface
`petsdsim/psdnode.h` (one node per handle, time in picoseconds, the host
calls "run until t", bus, log, probes and display come back as callbacks
with a timestamp). petsdsim is a thin command line around it (simlink to
VICE, VCD captures); psd2sim is to become the common device host using the
same library. The firmware may write log lines and status (`!image name`)
into a console register (simavr console, see `psdnode.h`); petsdsim prints
them as `LOG` and `STATUS` lines.

### Windows

No WSL needed. The GitHub workflow "sim - Windows build" (Actions tab of
this repo, started by hand) builds `petsdsim.exe`, `psd2sim.exe` and the
petSD+ firmware with MSYS2 and packs them with the launcher into the
artifact `petsd-sim-windows`. xpet comes from the workflow "simlink -
Windows GTK3 build" of VICE-LRE-SIMLINK, now named "VICE all-in-one -
Windows GTK3 build" (artifact `vice-gtk3-win64-all-in-one`):
unpack the VICE zip inside it next to `petsd-sim.py`; the folder
`GTK3VICE-...` with `bin\xpet.exe` is found automatically (as is a folder
`vice`), otherwise pass `--xpet`.
Then, with Python 3 for Windows:

```
py petsd-sim.py --new-sd card.img
py petsd-sim.py --avr  --sd card.img      petSD+ (firmware included)
py petsd-sim.py --pico --sd card.img      petSD2 (firmware included)
```

To build it yourself: MSYS2 shell UCRT64 with the packages listed in the
workflow file, then the same `make CC=gcc` / `cargo build --release` steps.

Both firmwares are prebuilt in `firmware/` (NODISKEMU-pico): petSD+ from
branch `v1.3.2-patches` (NODISKEMU 1.3.2 plus the fixes for 1.3.3, dae7764), petSD2 from branch
`petsd2-1.3.2` (a056762, the default branch). To build the petSD2 firmware yourself you need the Pico SDK;
in NODISKEMU-pico: `cmake -S pico -B pico/build-emu -DPSD2_EMU=1
-DPICO_BOARD=petsd2_dip40 && make -C pico/build-emu`, then `--pico
pico/build-emu/petsd2.bin`.

Tests for the petSD+ simulator:

- `make -C petsdsim test` – checks that the simavr in use fires an
  interrupt enabled while its flag is set (INT0, PCINT, timer), and the
  node interface (console, status lines, reset, stop on output, late bus
  input, two nodes in one process), without a PET.
- `petsdsim/test/run-dir60.sh [-k] [firmware.elf]` – DIRECTORY of 60 files
  three times on an 8032, judged by exit code (0 = passed). Firmware older
  than NODISKEMU-pico 5070df3 hits a rare timing window there
  (`?DEVICE NOT PRESENT` in line 10, see the comment in the script); `-k`
  accepts exactly that abort. `DELAY=n` shifts the start to try other
  timings.
- `petsdsim/test/run-drive1.sh [-a] [firmware.elf]` – block commands (U1,
  B-A) on drive 0 and 1 of a single-drive device in three configurations;
  drive 1 without its own line in NODISKEMU.CFG must answer 74 (since the
  1.3.3 fixes), `-a` expects the old behaviour of 1.3.2.
- `petsdsim/test/run-ifc.sh [-a] [firmware.elf]` – reset of the PET (IFC):
  the error channel keeps its message after IFC (since AndyG's 1.3.3 fix),
  `-a` expects the old 73. Input after the reset comes from a monitor
  tracepoint (`keybuf`), because VICE drops the rest of `-keybuf` on reset.
- `petsdsim/test/run-u1.sh [firmware.elf]` – a U1 block read followed at
  once by TALK (machine code, about 100 µs later), 200 times: the drive
  must not release the bus while it holds the new ATN cycle.

To test your own NODISKEMU changes on the petSD+, build the firmware as
usual (`make CONFIG=configs/config-petSD+`) and pass the `.elf` with `--avr`.

## Comparing petSD+ and petSD2

Both simulators can run without a PET, with a key sequence in simulated
time, and log every LCD change:

```
PSD2_LCDDUMP=1 PSD_KEYS="7000:SEL:300,8500:NEXT:200" PSD_RTC_START=1795370400 \
  petsdsim/petsdsim -p -t 13000 NODISKEMU.elf card.img - 2> avr.log
PSD2_LCDDUMP=1 PSD_KEYS="7000:SEL:300,8500:NEXT:200" PSD_RTC_START=1795370400 PSD2_SOLO=13000 \
  psd2sim/target/release/psd2sim -b dip40 -s card.img firmware/petsd2-dip40-emu.bin x 2> pico.log
python3 psdpanel/tools/lcdcmp.py avr.log pico.log
```

(`PSD_KEYS`: from ms, buttons, for ms. Both reach their status screen after
about 6.3 s. `PSD_RTC_START` makes the clock reproducible; `PSD_RTC_OSF_MS=ms` reports
the oscillator stop flag until then (`1e12` = a dead battery), `PSD_RTC_LOG=1`
logs each read of that flag with its simulated time.)

## Bus captures for GTKWave (petSD+)

With `--vcd DIR` the petSD+ simulator writes one VCD file per bus transfer
into DIR, to be opened with GTKWave (<https://gtkwave.sourceforge.net/>,
also as a Windows build). A capture starts with the first ATN after a quiet
bus (with 1 ms of history), ends right after a CLOSE, otherwise after 250 ms
without a change (`petsdsim -G ms`). The file name tells what happened:

```
20261123-111040-793_d11_DIR.vcd           DIRECTORY / LOAD"$"
20261123-111044-858_d11_CMD_i0.vcd        command channel 15
20261123-111044-931_d11_LOAD_0_f07.seq.vcd
20261123-111100-002_d11_TALK2.vcd         reading on without OPEN (GET#)
```

Signals: `pet.*` and `petsd.*` are what each side drives, `bus.*` the
resulting level (electrical: 0 = pulled low), `petsd.TE` the 75160/75161
direction, `petsd.SD_CS` the card select and `petsd.ATN_ISR` the ATN
interrupt routine running. `bus.BYTE` shows every transferred byte decoded
(`LISTEN_11`, `OPEN_15`, `49_'I'`, `30_'0'_EOI`, ...). Times are simulated
nanoseconds. Examples are in `petsdsim/examples/`.

With the environment variable `PSD_HANG=1` petsdsim reports when the
firmware has accepted a byte (NRFD held low, NDAC released) but has not
finished the handshake 1 ms after DAV went high again. The line gives the
AVR program counter and the top of the stack (`petsdsim ... ms: HAENGER PC
...`); `avr-addr2line -f -e NODISKEMU.elf 0x<PC>` names the function. This
found a dropped UNLISTEN in firmware older than 2026-11-22. Lines during the
first 7 s (boot) and while ATN is low are normal.

## Status and limits

- Tested on Linux (Ubuntu) and by Torsten (tuti) on a Raspberry Pi 5
  (Debian 12). macOS and the native Windows build are expected to work but have not been
  tried yet — please report what happens.
- Wayland: if the PET window stays black, start with `GDK_BACKEND=x11`.
- `petsdsim -l us` (lookahead, default 2 µs) delays every reaction of the
  drive by that time. Much more than the default breaks the ATN handshake
  (`-l 20` gives `?DEVICE NOT PRESENT`).
- IEEE-488 only: the petSD+ IEC port (J4) is not simulated. The petSD2's
  IEC host (relay to serial drives) is, see `README-petSD2.md` in
  NODISKEMU-pico.
- The card is always inserted and not write-protected.
- The ATtiny25 is modelled by function (contrast, brightness, IEC enable),
  the page shows contrast/brightness only approximately.
- Clock: DS3231 (the PCF8583 the firmware also probes is not modelled).
