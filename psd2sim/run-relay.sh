#!/bin/sh
# run-relay.sh name zyklen keybuf d64 [drivetype] - xpet + petSD2 (psd2sim) + xdrive
N=$1; C=$2; K=$3; D=$4; TY=${5:-1541}
SIM=$(cd "$(dirname "$0")" && pwd)
. "$SIM/env.sh"
cd "$WORK"
cp ${SDIMG:-sd.img} sd_$N.img
cp "$D" d_$N.img
rm -f /dev/shm/simlink-${N}i /dev/shm/simlink-${N}c
timeout 2400 "$PSD2SIM" $PSD2OPT -s sd_$N.img "$FW" ${N}i ${N}c > b_$N.log 2>&1 &
B=$!
sleep 0.5
timeout 2400 $VICE/src/xdrive -default -directory $VICE/data +sound $XDOPT -iecsimlink ${N}c -drive8type $TY \
    -8 d_$N.img -warp -limitcycles $((C + 3000000)) > d_$N.log 2>&1 &
X=$!
sleep 0.5
timeout 2400 $VICE/src/xpet -default -directory $VICE/data +sound -model 4032 $XARGS -drive8type 0 +busdevice8 \
    -ieeesimlink ${N}i -warp -limitcycles $C -exitscreenshot s_$N.png -keybuf "$K" > x_$N.log 2>&1 &
P=$!
# Wachhund: Waehrend einer Relais-Uebertragung (letzte Meldung "relay 1581 ...")
# meldet die Firmware jeden Block; kommt RELAY_WD Sekunden (Standard 15, die
# Simulation laeuft etwa 2,5x langsamer als echt) nichts Neues, haengt sie.
# Sonst (Start, BASIC-Wartezeit, Standard-SAVE auf SD ohne Meldungen) gilt
# RELAY_WD0 (Standard 300) ohne Aenderung an Log oder Images.
WD=${RELAY_WD:-15}; alt=""; still=0
while kill -0 $P 2>/dev/null; do
  sleep 1
  neu=$(stat -c %s.%Y b_$N.log d_$N.img sd_$N.img 2>/dev/null | tr '\n' ' ')
  if [ "$neu" = "$alt" ]; then still=$((still + 1)); else still=0; alt=$neu; fi
  lim=${RELAY_WD0:-300}
  grep -a relay b_$N.log 2>/dev/null | tail -1 | grep -q "relay 1581 " && lim=$WD
  # Ende: steht RELAY_END RELAY_END_N-mal (Standard 1) im Firmware-Log, nach
  # RELAY_TAIL Sekunden (Standard 5) beenden statt bis zur Taktgrenze zu laufen.
  # Die 1581 schreibt ihren Spur-Cache erst beim Spurwechsel zurueck; der Test
  # muss danach also etwas von einer anderen Spur lesen.
  if [ -n "$RELAY_END" ] && [ "$(grep -ac "$RELAY_END" b_$N.log 2>/dev/null)" -ge ${RELAY_END_N:-1} ]; then
    ende=$((${ende:-0} + 1))
    if [ $ende -ge ${RELAY_TAIL:-5} ]; then kill $P $X 2>/dev/null; break; fi
  fi
  if [ $still -ge $lim ]; then
    echo "WACHHUND: $lim s ohne Fortschritt, Lauf abgebrochen" >> b_$N.log
    kill $P $X 2>/dev/null
    break
  fi
done
wait $P 2>/dev/null
wait $X 2>/dev/null
sleep 0.5
kill $B 2>/dev/null; wait $B 2>/dev/null
