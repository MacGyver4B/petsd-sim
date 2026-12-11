#!/bin/sh
# run-drive1.sh - Blockbefehle (U1, B-A) auf Laufwerk 0 und 1 in drei Faellen:
#   A ohne NODISKEMU.CFG (Laufwerk 1 = Laufwerk 0, CD:T.D64 vorher)
#   B nur "11:0 = /T.D64"            -> Laufwerk 1: 74,DRIVE NOT READY (ab 1.3.3)
#   C "11:0" und "11:1 = /T.D64"     -> alles OK
# FW=... ./run-drive1.sh ; Bildschirme in $WORK/s_drv1[ABC].png
T=$(dirname "$0"); T=$(cd "$T" && pwd)
SIM=$(cd "$T/.." && pwd)
. "$SIM/env.sh"
P=$VICE/src
$P/tools/petcat/petcat -w40 -l 0401 -o $WORK/drive1.prg -- $T/drive1.bas || exit 2
$P/tools/petcat/petcat -w40 -l 0401 -o $WORK/drive1cd.prg -- $T/drive1cd.bas || exit 2
cd "$WORK" || exit 2
inimg() {   # B/C: Laufwerk 0 ist T.D64, das Testprogramm muss im Image liegen
  mcopy -n -o -i sdu.img@@1M ::/T.D64 tu.d64
  $P/c1541 -attach tu.d64 -write drive1.prg u1test > /dev/null 2>&1
  mcopy -o -i sdu.img@@1M tu.d64 ::/T.D64
}
for f in ${FAELLE:-A B C}; do
  cp sd.img sdu.img
  case $f in
    A) mcopy -o -i sdu.img@@1M drive1cd.prg ::/u1test.prg ;;
    B) printf '11:0 = /T.D64\r\n' > cfg.txt ;;
    C) printf '11:0 = /T.D64\r\n11:1 = /T.D64\r\n' > cfg.txt ;;
  esac
  [ $f != A ] && { mcopy -o -i sdu.img@@1M cfg.txt ::/NODISKEMU.CFG; inimg; }
  $SIM/run-xpet.sh drv1$f 30000000 'load"u1test*",11\nrun\n' sdu.img > /dev/null 2>&1
  echo "$f: s_drv1$f.png"
done
