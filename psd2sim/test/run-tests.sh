#!/bin/sh
# run-tests.sh - Regressionstest petSD2-Firmware gegen xpet (psd2sim)
#   FW=... ./run-tests.sh      Ergebnis: Zeilen mit FEHLER, Ausgang 1 bei Fehlern
# Erwartet $WORK/sd.img und $WORK/t.d81 (test/mkwork.sh).
# Bekannt (NODISKEMU selbst, auch petSD+): REL auf FAT ohne x00 laesst sich
# nicht ohne Satzlaenge wieder oeffnen ("REL NEU"), REL in Images fehlt ganz.
T=$(dirname "$0"); T=$(cd "$T" && pwd)
SIM=$(cd "$T/.." && pwd)
. "$SIM/env.sh"
P=$VICE/src
$P/tools/petcat/petcat -w40 -l 0401 -o $T/psdtest.prg -- $T/psdtest.bas || exit 2
cd "$WORK" && cp sd.img sdt.img && mcopy -o -i sdt.img@@1M t.d81 $T/psdtest.prg ::/ || exit 2
# DIP40 (LCD, Uhr) zeigt erst ~6,3 s das Startbild; vorher kein Bus -> warten
case "${PSD2ARGS:-}" in *dip40*) W='fori=1to4000:next\n' ;; *) W= ;; esac
$T/../run-xpet.sh tst 60000000 "$W"'load"psdtest*",11\nrun\n' sdt.img > /dev/null 2>&1
# das Protokoll heisst je nach Stand TESTLOG.SEQ (ab 1.3.2: Typ als Endung),
# TESTLOG.S00 (x00) oder TESTLOG
mtype -i sd_tst.img@@1M ::TESTLOG.SEQ > log.txt 2>/dev/null \
  || mtype -i sd_tst.img@@1M ::TESTLOG.S00 > log.txt 2>/dev/null \
  || mtype -i sd_tst.img@@1M ::TESTLOG > log.txt 2>/dev/null || { echo "kein Testprotokoll"; exit 1; }
# x00-Kopf (26 Bytes, "C64File") ueberspringen
head -c 7 log.txt | grep -q C64File && { tail -c +27 log.txt > log2.txt; mv log2.txt log.txt; }
n=$(tr '\r' '\n' < log.txt | grep -ac ': ')
bad=$(tr '\r' '\n' < log.txt | grep -a ': FEHLER' | grep -av '^REL NEU:')
echo "$n Tests"; [ -z "$bad" ] && { echo "alle ok (REL NEU bekannt)"; exit 0; }
echo "$bad"; exit 1
