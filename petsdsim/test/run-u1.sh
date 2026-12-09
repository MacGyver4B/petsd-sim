#!/bin/sh
# run-u1.sh - Prueftest petSD+: ATN, waehrend ein U1-Befehl noch laeuft (8032)
#
#   test/run-u1.sh [firmware.elf]
#
# Ausgang 0 = bestanden, 1 = Fehler, 2 = Aufbau/Werkzeuge fehlen.
#
# Prueft den U1-Fix ("IEEE: don't release the bus when a new ATN cycle has
# already begun", NODISKEMU-pico 6db7c29 bzw. 82ae095): Ein kleines
# Maschinenprogramm (62 Byte ab 826, Kernal-Routinen von BASIC 4: LISTEN
# $F0D5, SECOND $F143, CIOUT $F19E, UNLSN $F1B9, TALK $F0D2, TKSA $F193,
# ACPTR $F1C0, UNTLK $F1AE) schickt "U1 2 0 t 0" an Kanal 15 und gleich
# danach TALK fuer Kanal 2 - rund 100 us spaeter, waehrend das Laufwerk den
# Block noch aus dem D64 auf der Karte liest (aus BASIC mit PRINT#/GET#
# kaeme das TALK erst nach 1-2 ms, dann ist der Befehl schon fertig). Die ATN-Routine haelt NRFD; gibt das
# Laufwerk danach den Bus trotzdem frei, meldet der PET ?DEVICE NOT PRESENT.
# 200 Bloecke ueber die Spuren 1-35 verteilt; ST ($96) nach jedem Block muss
# 0 sein, am Ende Fehlerkanal 00.
# Ohne den U1-Fix bricht der Test ab (geprueft am 4.12.2026).
#
# Bewertung wie run-dir60.sh: letzter Bildschirm aus xpet -screenlogfull,
# "#end" und " 0 ok" = bestanden, BASIC-Fehler beendet xpet (-screenexit).
#
# Testregeln (docufolder testregeln/vice-testlaeufe.md): -seed 1. Den
# Wobble, den -default einschaltet, braucht es hier nicht in zwei Laeufen:
# er wirkt nur auf emulierte Laufwerke, der petSD+ haengt mit -drive8type 0
# als Busgeraet am IEEE-Bus. VICE: Fork VICE-LRE-SIMLINK, Branch all-in-one.
#
# Umgebung: VICE, PETSDSIM, WORK, KEEP wie run-dir60.sh. Braucht mtools und
# petcat/c1541 aus dem VICE-Build.

T=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$T/../.." && pwd)
ELF=${1:-$R/firmware/NODISKEMU-petSD+.elf}
VICE=${VICE:-$R/vice-simlink/vice}
PETSDSIM=${PETSDSIM:-$R/petsdsim/petsdsim}
PETCAT=$VICE/src/tools/petcat/petcat
C1541=$VICE/src/c1541
XPET=$VICE/src/xpet
for f in "$ELF" "$PETSDSIM" "$PETCAT" "$C1541" "$XPET"; do
    [ -f "$f" ] || { echo "run-u1: $f fehlt"; exit 2; }
done
command -v mcopy >/dev/null || { echo "run-u1: mcopy (mtools) fehlt"; exit 2; }
case $ELF in /*) ;; *) ELF=$(pwd)/$ELF ;; esac

WORK=${WORK:-$(mktemp -d /tmp/u1.XXXXXX)}
mkdir -p "$WORK" && cd "$WORK" || exit 2
[ -n "$KEEP" ] || trap 'rm -rf "$WORK"' EXIT

rm -f card.img card.eep t.d64
python3 "$R/petsd-sim.py" --new-sd card.img >/dev/null || exit 2
"$C1541" -format "u1test,01" d64 t.d64 >/dev/null 2>&1 || exit 2
printf '%s\n' \
    '10 open15,11,15,"cd:t.d64":input#15,e,e$:ife>1thenprinte;e$:stop' \
    '20 open2,11,2,"#":fori=0to61:reada:poke826+i,a:next' \
    '30 forn=1to200:t=1+(n-int(n/35)*35):s$="u1 2 0"+str$(t)+" 0":poke895,len(s$)' \
    '40 forj=1tolen(s$):poke895+j,asc(mid$(s$,j,1)):next:poke150,0:sys826' \
    '50 ifpeek(150)thenprint"st";peek(150);"bei";n:stop' \
    '60 next:input#15,e,e$,t,s:printe;e$;t;s:close2' \
    '70 print#15,"cd:_":close15:print"#end"' \
    '100 data 169,11,133,212,32,213,240,169,111,32,67,241,169,0,141,125,3,174,125,3,189,128,3,32,158,241,238,125,3,173,125' \
    '110 data 3,205,127,3,208,236,32,185,241,169,11,133,212,32,210,240,169,98,32,147,241,32,192,241,141,126,3,32,174,241,96' > u1t.bas
"$PETCAT" -w40 -l 0401 -o u1t.prg -- u1t.bas || exit 2
mcopy -i card.img@@1M u1t.prg t.d64 ::/ || exit 2

BUS=u1-$$
rm -f /dev/shm/simlink-$BUS
"$PETSDSIM" -p -e card.eep "$ELF" card.img $BUS > drive.log 2>&1 &
D=$!
sleep 0.5
XVFB=
[ -z "$DISPLAY" ] && command -v xvfb-run >/dev/null && XVFB="xvfb-run -a"
timeout 1200 $XVFB "$XPET" -default -seed 1 -directory "$VICE/data" +sound -model 8032 \
    -drive8type 0 +busdevice8 -ieeesimlink $BUS -warp -limitcycles 60000000 \
    -screenlog screen.log -screenlogfull -screenexit \
    -keybuf 'fori=1to9000:next:dload"u1t",u11\nrun\n' > xpet.log 2>&1
X=$?
wait $D
# xvfb-run ersetzt den Ausgang manchmal durch einen eigenen (5)
E=$(sed -n 's/^@[0-9]* exit \([0-9]*\).*/\1/p' screen.log | tail -1)
[ -n "$E" ] && X=$E

awk '/^@[0-9]+ screen/{n=NR} {l[NR]=$0} END{for(i=n;i<=NR;i++)print l[i]}' \
    screen.log > last.txt
cat last.txt
if [ $X = 3 ]; then
    echo "run-u1: FEHLER (BASIC-Fehler)"
    exit 1
fi
if grep -q '^| #end' last.txt && grep -q '^|  0 ok' last.txt; then
    echo "run-u1: bestanden"
    exit 0
fi
echo "run-u1: FEHLER (kein \"#end\" mit \"0 ok\", xpet Ausgang $X)"
exit 1
