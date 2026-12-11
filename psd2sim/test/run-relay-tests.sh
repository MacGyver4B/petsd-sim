#!/bin/sh
# run-relay-tests.sh [fall...] - Relais-Regression petSD2 (xpet + psd2sim + xdrive)
# Faelle: std1541 ar1541 ar1571 ar1581 absent; ohne Angabe alle.
# Ergebnis je Fall in $WORK/ergebnis.txt (Testdaten: test/mkwork.sh); PSD2_COARSE=8 fuer feines Raster.
SIM=$(cd "$(dirname "$0")/.." && pwd)
. "$SIM/env.sh"
R=$SIM/run-relay.sh
OUT=$WORK/ergebnis.txt
cd "$WORK" || exit 2
K='fori=1to2000:next\nload"big2",9\nsave"@:chk",11\nsave"neu",9\n10 open1,9,15:input#1,a,b$:close1:printa;b$\nrun\nload"nix",9\n'
# DIP40 (LCD, Uhr) zeigt erst ~6,3 s das Startbild; vorher kein Bus -> laenger warten
case "${PSD2OPT:-}" in *dip40*) K=$(printf '%s' "$K" | sed 's/fori=1to2000/fori=1to4000/') ;; esac

check() {   # name image
  n=$1; img=$2; ok=1
  rm -f chk_$n.bin neu_$n.bin
  # die Firmware legt CHK als x00 an (CHK.P00, 26 Bytes Kopf), aeltere ohne
  if mcopy -n -o -i sd_$n.img@@1M ::CHK.P00 chk_$n.p00 2>/dev/null; then
    tail -c +27 chk_$n.p00 > chk_$n.bin; rm -f chk_$n.p00
  else
    mcopy -n -o -i sd_$n.img@@1M ::CHK chk_$n.bin 2>/dev/null
  fi
  $VICE/src/c1541 -attach d_$n.img -read neu neu_$n.bin >/dev/null 2>&1
  l=$(cmp -s big2 chk_$n.bin && echo ok || echo FEHLER)
  s=$(cmp -s big2 neu_$n.bin && echo ok || echo FEHLER)
  [ -n "${NOSAVE:-}" ] && s="- (kein SAVE im Testfall)"
  info=$(grep -o 'WACHHUND[^,]*\|relay 1581 SAVE: Block [0-9]* Byte.*\|relay AR6 [0-9]*: [0-9]* Bytes in [0-9]* ms ([0-9]* B/s)\|relay Burst [0-9]*: [0-9]* Bytes in [0-9]* ms ([0-9]* B/s)\|relay SAVE [A-Za-z0-9]*: [0-9]* Bytes in [0-9]* ms\|nicht moeglich[^,]*' b_$n.log | tr '\n' ';')
  echo "$(date +%H:%M) $n: LOAD $l, SAVE $s | $info" >> $OUT
}

run() {     # name image drivetype sdimg [zyklen]
  RELAY_END=$RELAY_END RELAY_END_N=$RELAY_END_N SDIMG=$4 $R $1 ${5:-50000000} "$K" $2 $3 > /dev/null 2>&1
  check $1 $2
}

# Standardweg (ohne AR6): nach dem SAVE noch einmal BIG2 laden. Erst der
# Spurwechsel laesst VICE (1541) bzw. die 1581 Verzeichnis und BAM ins Image
# zurueckschreiben; ohne ihn lief der Test bis zum Wachhund, der VICE vor dem
# Zurueckschreiben beendete ("neu" *prg, 0 Bloecke). Ende nach dem 2. LOAD
# (letzter Block von BIG2: 244 Bytes).
stdt() {    # name image drivetype
  K="${K}"'load"big2",9\n' RELAY_END='relay Kanal 0: 244 Bytes (Ende)' RELAY_END_N=2 \
    run $1 $2 $3 sd.img 400000000
}

# kleine Dateien (1 und 2 Bloecke) direkt vom PET auf die 1581 speichern;
# Vergleich mit petcat (k1.txt/k2.txt im Arbeitsordner), Verzeichnis zeigen;
# danach LOAD von Spur 39, damit die 1581 ihren Spur-Cache zurueckschreibt
small() {   # name text drivetype
  n=$1; t=$2
  k='fori=1to2000:next\n'"$(awk '{printf "%s\\n", $0}' $t)"'save"neu",9\nrun\nload"big2",9\n'
  RELAY_END=${RELAY_END-'relay AR6 1581'} SDIMG=sd_ar.img $R $n ${4:-30000000} "$k" ar.d81 $3 > /dev/null 2>&1
  rm -f neu_$n.bin
  $VICE/src/c1541 -attach d_$n.img -read neu neu_$n.bin >/dev/null 2>&1
  $VICE/src/tools/petcat/petcat -w2 -l 0401 -o ref_$n.prg -- $t 2>/dev/null
  s=$(cmp -s ref_$n.prg neu_$n.bin && echo ok || echo FEHLER)
  d=$($VICE/src/c1541 -attach d_$n.img -dir 2>/dev/null | grep -i neu | tr -s ' ')
  info=$(grep -o 'WACHHUND[^,]*\|relay SAVE [A-Za-z0-9]*: [0-9]* Bytes in [0-9]* ms' b_$n.log | tr '\n' ';')
  echo "$(date +%H:%M) $n: SAVE $s, Verzeichnis: $d | $info" >> $OUT
}

# Vergleich der Uebertragungsarten (Messung): relay_force in der Firmware
# 1 = AR6, 2 = Burst, 3 = Standard; LOAD, SAVE, LOAD (Spurwechsel fuer die 1581)
vgl() {     # name image drivetype modus
  n=$1; adr=$(arm-none-eabi-nm "${FW%.bin}.elf" | awk '$3=="relay_force"{print "0x"$1}')
  K='fori=1to2000:next\nload"big2",9\nsave"@:chk",11\nsave"neu",9\nload"big2",9\n'
  PSD2_SET="$adr=$4" RELAY_END='relay LOAD fertig' RELAY_END_N=2 SDIMG=sd_ar.img \
    $R $n 400000000 "$K" $2 $3 > /dev/null 2>&1
  check $n $2
  echo "   $(grep -ao 'relay LOAD fertig[^\r]*\|relay SAVE [A-Za-z]*: [0-9]* Bytes in [0-9]* ms\|relay \(AR6\|Burst\) [0-9]*: [0-9]* Bytes[^,]*' b_$n.log | tr '\n' ';')" >> $OUT
}

dirt() {    # name image drivetype modus - "$" zweimal laden, je auf SD sichern
  n=$1; adr=$(arm-none-eabi-nm "${FW%.bin}.elf" | awk '$3=="relay_force"{print "0x"$1}')
  K='fori=1to2000:next\nload"$",9\nsave"d1",11\nload"$",9\nsave"d2",11\n'
  PSD2_SET="$adr=$4" RELAY_END='relay CLOSE 0' RELAY_END_N=2 RELAY_TAIL=${RELAY_TAIL:-20} \
    SDIMG=sd_ar.img $R $n 200000000 "$K" $2 $3 > /dev/null 2>&1
  for f in D1 D2; do   # mit x00 (aeltere Firmware) oder ohne (ab 1.3.2: PRG ohne x00)
    if mcopy -n -o -i sd_$n.img@@1M ::$f.P00 /dev/null 2>/dev/null; then
      mcopy -n -o -i sd_$n.img@@1M ::$f.P00 /dev/stdout 2>/dev/null | tail -c +27 > ${f}_$n.bin
    else
      mcopy -n -o -i sd_$n.img@@1M ::$f /dev/stdout 2>/dev/null > ${f}_$n.bin
    fi
  done
  echo "$(date +%H:%M) $n: D1 $(wc -c < D1_$n.bin) B, D2 $(wc -c < D2_$n.bin) B, $(cmp -s D1_$n.bin D2_$n.bin && echo gleich || echo VERSCHIEDEN) | $(grep -ao 'relay DIR[^\r]*' b_$n.log | tr '\n' ';')" >> $OUT
}

[ $# -eq 0 ] && set -- std1541 ar1541 ar1571 ar1581 absent
for c in "$@"; do
  case $c in
    std1541) stdt std1541 ar.d64 1541 ;;
    ar1541)  run ar1541 ar.d64 1541 sd_ar.img ;;
    ar1571)  run ar1571 ar.d64 1571 sd_ar.img ;;
    big1581) K=${K%load\"nix\",9\\n}'load"big2",9\n'; RELAY_END='relay AR6 1581' RELAY_END_N=2 run big1581 ar.d81 1581 sd_ar.img 190000000 ;;  # SAVE, danach LOAD von Spur 39 (schreibt den Cache zurueck), Ende nach dem 2. LOAD
    ar1581)  K="$K"'load"big2",9\n'; RELAY_END='relay AR6 1581: [0-9]* Bytes' RELAY_END_N=2 run ar1581 ar.d81 1581 sd_ar.img 190000000 ;;  # AR6-SAVE ueber den 1581-Speichercode (ROM $9A4B); wie big1581 danach LOAD von Spur 39 (Spur-Cache zurueckschreiben), Ende nach dem 2. AR6-LOAD
    k1581a)  small k1581a k1.txt 1581 ;;
    k1581b)  small k1581b k2.txt 1581 ;;
    std1581) stdt std1581 ar.d81 1581 ;;
    bs1571)  # Burst-LOAD von doppelseitiger 1571, erzwungen (relay_force=2; von
             # sich aus nimmt die Firmware dort inzwischen AR6), nur LOAD
             adr=$(arm-none-eabi-nm "${FW%.bin}.elf" | awk '$3=="relay_force"{print "0x"$1}')
             K="${K%%load*}"'load"big2",9\nsave"@:chk",11\nload"big2",9\n'
             PSD2_SET="$adr=2" NOSAVE=1 RELAY_END='relay Burst 1571: [0-9]* Bytes' RELAY_END_N=2 run bs1571 ds.d71 1571 sd_ar.img 190000000 ;;
    dir41)  dirt dir41 ar.d64 1541 0 ;;     # Verzeichnis aus dem Cache
    dir41s) dirt dir41s ar.d64 1541 3 ;;    # Vergleich: Standard
    dirmx)  dirt dirmx mix.d64 1541 0 ;;    # 11 Eintraege, gesperrt, nicht geschlossen
    dirmxs) dirt dirmxs mix.d64 1541 3 ;;
    dir71)  dirt dir71 ds.d71 1571 0 ;;
    dir71s) dirt dir71s ds.d71 1571 3 ;;
    v71ds)  vgl v71ds ds.d71 1571 1 ;;
    v71f)   vgl v71f fresh.d71 1571 1 ;;   # frische doppelseitige Diskette, AR6
    v71fs)  vgl v71fs fresh.d71 1571 3 ;;  # dieselbe, Standard erzwungen
    v1541a) vgl v1541a ar.d64 1541 1 ;;
    v1541s) vgl v1541s ar.d64 1541 3 ;;
    v1571a) vgl v1571a ar.d64 1571 1 ;;
    v1571b) vgl v1571b ar.d64 1571 2 ;;
    v1571s) vgl v1571s ar.d64 1571 3 ;;
    v1581a) vgl v1581a ar.d81 1581 1 ;;
    v1581b) vgl v1581b ar.d81 1581 2 ;;
    v1581s) vgl v1581s ar.d81 1581 3 ;;
    ds1571)  run ds1571 ds.d71 1571 sd_ar.img 190000000 ;;
    ss1571)  run ss1571 ar.d64 1571 sd_ar.img ;;
    absent)  SDIMG=sd_ar.img $R absent 20000000 'fori=1to2000:next\nload"big2",9\nsave"neu",9\n' ar.d64 0 > /dev/null 2>&1
             echo "$(date +%H:%M) absent: siehe s_absent.png" >> $OUT ;;
  esac
done
