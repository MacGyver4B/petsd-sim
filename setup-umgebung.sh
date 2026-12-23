#!/bin/sh
# setup-umgebung.sh - Werkbank fuer petsd-sim auf einem frischen Linux aufbauen
#
# Baut alles, was die Simulation und die Firmware-Builds brauchen, und legt die
# Testdaten an. Gedacht fuer eine leere Cloud-Umgebung (Ubuntu 24.04), laeuft
# aber auch auf Debian/Ubuntu-Rechnern. Jeder Schritt wird uebersprungen, wenn
# sein Ergebnis schon da ist; ein zweiter Lauf kostet also nur Sekunden.
#
#   ./setup-umgebung.sh            alles
#   ./setup-umgebung.sh pakete     nur einzelne Schritte (Liste siehe unten)
#
# Schritte: pakete vice sdk firmware-quellen psdpanel psd2sim petsdsim testdaten pruefen
#
# Umgebung (alles optional):
#   NDE=...          NODISKEMU-pico (Vorgabe: ./NODISKEMU-pico, sonst geklont)
#   NDE_ZWEIG=...    Zweig beim Klonen (Vorgabe petsd2-1.3.2)
#   VICE_ZWEIG=...   Zweig von VICE-LRE-SIMLINK (Vorgabe all-in-one); ein
#                    neuer Lauf holt ihn neu und baut inkrementell nach
#   PICO_SDK_PATH    Pico-SDK (Vorgabe ../pico-sdk neben petsd-sim)
#   PICO_SDK_TAG     SDK-Version (Vorgabe 2.1.1, damit ist NODISKEMU-pico getestet)
#   DOCU=...         docufolder (Vorgabe ../docufolder), fuer das AR6-Modul
#   AR6CRT=...       Action Replay 6 als .crt (Vorgabe aus DOCU/cbm-rom/modul)
#   WORK=...         Testdaten (Vorgabe /tmp/psd)
#   JOBS=...         parallele Build-Jobs (Vorgabe nproc)
#
# Danach z. B.:
#   cd psd2sim && VICE=$PWD/../vice-simlink/vice FW=... ./test/run-tests.sh

set -e
ROOT=$(cd "$(dirname "$0")" && pwd)
cd "$ROOT"

NDE=${NDE:-$ROOT/NODISKEMU-pico}
NDE_ZWEIG=${NDE_ZWEIG:-petsd2-1.3.2}
VICE_ZWEIG=${VICE_ZWEIG:-all-in-one}
VICE_DIR=$ROOT/vice-simlink
PICO_SDK_PATH=${PICO_SDK_PATH:-$(cd "$ROOT/.." && pwd)/pico-sdk}
PICO_SDK_TAG=${PICO_SDK_TAG:-2.1.1}
DOCU=${DOCU:-$(cd "$ROOT/.." && pwd)/docufolder}
AR6CRT=${AR6CRT:-$DOCU/cbm-rom/modul/ar60pal-fastload.crt}
WORK=${WORK:-/tmp/psd}
JOBS=${JOBS:-$(nproc)}
export PICO_SDK_PATH WORK

schritt() { printf '\n=== %s (%s)\n' "$1" "$(date +%H:%M:%S)"; }

pakete() {
    schritt "Pakete (apt)"
    SUDO=; [ "$(id -u)" = 0 ] || SUDO=sudo
    $SUDO apt-get update -qq
    # Grundlagen, VICE headless, Firmware (ARM), petSD+ (AVR, simavr), Testdaten
    DEBIAN_FRONTEND=noninteractive $SUDO apt-get install -y -qq \
        build-essential git cmake pkg-config python3 curl \
        autoconf automake libtool flex bison xa65 dos2unix texinfo libevdev-dev \
        zlib1g-dev libpng-dev \
        gcc-arm-none-eabi libnewlib-arm-none-eabi libstdc++-arm-none-eabi-newlib \
        gcc-avr avr-libc binutils-avr libelf-dev \
        mtools dosfstools > /dev/null
    if ! command -v cargo > /dev/null; then
        curl -sSf https://sh.rustup.rs | sh -s -- -y --profile minimal
        . "$HOME/.cargo/env"
    fi
}

vice() {
    schritt "VICE-LRE-SIMLINK ($VICE_ZWEIG), headless"
    if [ ! -d "$VICE_DIR" ]; then
        git clone -q -b "$VICE_ZWEIG" \
            https://github.com/MacGyver4B/VICE-LRE-SIMLINK.git "$VICE_DIR"
    else
        # all-in-one wird bei jedem VICE-Update neu zusammengebaut (kein
        # Vorspulen moeglich). Lokal liegt dort nie eigene Arbeit; bei
        # Aenderungen im Klon trotzdem nicht ueberschreiben, sondern anhalten.
        git -C "$VICE_DIR" fetch -q origin "$VICE_ZWEIG"
        alt=$(git -C "$VICE_DIR" rev-parse --short HEAD)
        neu=$(git -C "$VICE_DIR" rev-parse --short FETCH_HEAD)
        if [ "$alt" != "$neu" ]; then
            if [ -n "$(git -C "$VICE_DIR" status --porcelain --untracked-files=no)" ]; then
                echo "VICE-Klon hat lokale Aenderungen - nicht aktualisiert ($alt, neu waere $neu)"; exit 1
            fi
            git -C "$VICE_DIR" reset -q --hard FETCH_HEAD
            echo "VICE aktualisiert: $alt -> $neu"
        fi
    fi
    V=$VICE_DIR/vice
    cd "$V"
    [ -x configure ] || ./autogen.sh > /dev/null
    # Im Quellbaum bauen: env.sh erwartet $VICE/src/xpet. autogen.sh legt
    # ungetrackte Makefile.in an - im VICE-Repo nie "git add -A".
    [ -f Makefile ] || ./configure -q --enable-headlessui --without-pulse \
        --without-alsa --disable-pdf-docs --disable-html-docs --without-libcurl
    make -j"$JOBS" > /tmp/vice-make.log 2>&1 || { tail -30 /tmp/vice-make.log; exit 1; }
    cd "$ROOT"
}

sdk() {
    schritt "Pico-SDK $PICO_SDK_TAG"
    if [ ! -f "$PICO_SDK_PATH/pico_sdk_init.cmake" ]; then
        git clone -q --depth 1 -b "$PICO_SDK_TAG" \
            https://github.com/raspberrypi/pico-sdk.git "$PICO_SDK_PATH"
        git -C "$PICO_SDK_PATH" submodule update -q --init --depth 1
    else
        echo "schon da: $PICO_SDK_PATH"
    fi
}

firmware_quellen() {
    schritt "NODISKEMU-pico ($NDE)"
    [ -d "$NDE" ] || git clone -q -b "$NDE_ZWEIG" \
        https://github.com/MacGyver4B/NODISKEMU-pico.git "$NDE"
    # CIT-Kern fuer die Images im PSRAM
    git -C "$NDE" submodule update -q --init
}

psdpanel() {
    schritt "psdpanel (Rust)"
    (cd psdpanel && cargo build -q --release)
}

psd2sim() {
    schritt "psd2sim (Rust, picoem)"
    (cd psd2sim && cargo build -q --release)
}

petsdsim() {
    schritt "petsdsim (simavr)"
    git submodule update -q --init simavr
    make -C petsdsim -j"$JOBS" SIMLINK_DIR="$VICE_DIR/vice/src/simlink" > /tmp/petsdsim-make.log 2>&1 \
        || { tail -30 /tmp/petsdsim-make.log; exit 1; }
}

testdaten() {
    schritt "Testdaten in $WORK"
    if [ ! -f "$AR6CRT" ]; then
        echo "AR6-Modul fehlt ($AR6CRT) - Testdaten uebersprungen"; return
    fi
    VICE=$VICE_DIR/vice NDE=$NDE AR6CRT=$AR6CRT sh psd2sim/test/mkwork.sh
}

pruefen() {
    schritt "Pruefen"
    ok=1
    for f in "$VICE_DIR/vice/src/xpet" "$VICE_DIR/vice/src/c1541" \
             "$VICE_DIR/vice/src/tools/petcat/petcat" \
             psd2sim/target/release/psd2sim petsdsim/petsdsim \
             "$PICO_SDK_PATH/pico_sdk_init.cmake" "$WORK/sd.img"; do
        if [ -e "$f" ]; then echo "  da:    $f"; else echo "  FEHLT: $f"; ok=0; fi
    done
    for c in arm-none-eabi-gcc avr-gcc cargo mcopy; do
        if command -v $c > /dev/null; then echo "  da:    $c"; else echo "  FEHLT: $c"; ok=0; fi
    done
    echo
    echo "  VICE=$VICE_DIR/vice  NDE=$NDE  WORK=$WORK  PICO_SDK_PATH=$PICO_SDK_PATH"
    [ $ok = 1 ] && echo "  Werkbank vollstaendig." || { echo "  Werkbank UNVOLLSTAENDIG."; return 1; }
}

[ -f "$HOME/.cargo/env" ] && . "$HOME/.cargo/env"
[ $# -gt 0 ] || set -- pakete vice sdk firmware-quellen psdpanel psd2sim petsdsim testdaten pruefen
for s in "$@"; do
    case $s in
        firmware-quellen) firmware_quellen ;;
        pakete|vice|sdk|psdpanel|psd2sim|petsdsim|testdaten|pruefen) $s ;;
        *) echo "unbekannter Schritt: $s"; exit 2 ;;
    esac
done
