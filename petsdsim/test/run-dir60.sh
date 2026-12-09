#!/bin/sh
# run-dir60.sh - Prueftest petSD+: DIRECTORY mit 60 Dateien, dreimal (8032)
#
#   test/run-dir60.sh [-k] [firmware.elf]
#
# Ausgang 0 = bestanden, 1 = Fehler, 2 = Aufbau/Werkzeuge fehlen.
#
# -k  der bekannte Abbruch ist erlaubt: ?DEVICE NOT PRESENT in Zeile 10
#     (Firmware-Zeitfenster: Timer-Interrupt verzoegert die ATN-Quittung
#     nach dem Zeilenzeiger). Behoben in NODISKEMU-pico petsd2-1.3 5070df3,
#     der Firmware in firmware/ seit 4.12.2026; -k nur noch fuer aeltere
#     Firmware. Gemeldet wird der Abbruch trotzdem, nur der Ausgang ist 0.
#
# Karte und Programm sind Byte fuer Byte die, mit denen der Abbruch
# gefunden wurde (deterministisch mit der Firmware vor 5070df3).
# Schon eine andere Programmlaenge verschiebt die Ladezeit gegen den
# Timer-Interrupt, dann trifft der Lauf das Zeitfenster nicht mehr - also
# nichts daran aendern. Deshalb auch keine Statuszeile per POKE: bewertet
# wird der letzte Bildschirm aus xpet -screenlogfull (vice
# src/pet/screenlog.c): "#end" und Fehlerkanal " 0 ok" = bestanden; ein
# BASIC-Fehler beendet xpet sofort (-screenexit, Ausgang 3).
#
# DELAY=n verschiebt den Start (Warteschleife im Tastaturpuffer, Vorgabe
# 9000 = der bekannte Fall), um andere Zeitlagen abzutasten.
#
# Testregeln (docufolder testregeln/vice-testlaeufe.md): -seed 1. Den
# Wobble, den -default einschaltet, braucht es hier nicht in zwei Laeufen:
# er wirkt nur auf emulierte Laufwerke, der petSD+ haengt mit -drive8type 0
# als Busgeraet am IEEE-Bus. VICE: Fork VICE-LRE-SIMLINK, Branch all-in-one.
#
# Umgebung: VICE (gebauter Fork, Vorgabe ../vice-simlink/vice), PETSDSIM,
# WORK (Arbeitsverzeichnis, Vorgabe mktemp), KEEP=1 (WORK nicht loeschen).
# Braucht mtools (mcopy) und petcat aus dem VICE-Build.

T=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$T/../.." && pwd)
KNOWN=0
[ "$1" = "-k" ] && { KNOWN=1; shift; }
ELF=${1:-$R/firmware/NODISKEMU-petSD+.elf}
VICE=${VICE:-$R/vice-simlink/vice}
PETSDSIM=${PETSDSIM:-$R/petsdsim/petsdsim}
PETCAT=$VICE/src/tools/petcat/petcat
XPET=$VICE/src/xpet
for f in "$ELF" "$PETSDSIM" "$PETCAT" "$XPET"; do
    [ -f "$f" ] || { echo "run-dir60: $f fehlt"; exit 2; }
done
command -v mcopy >/dev/null || { echo "run-dir60: mcopy (mtools) fehlt"; exit 2; }
case $ELF in /*) ;; *) ELF=$(pwd)/$ELF ;; esac

WORK=${WORK:-$(mktemp -d /tmp/dir60.XXXXXX)}
mkdir -p "$WORK" && cd "$WORK" || exit 2
[ -n "$KEEP" ] || trap 'rm -rf "$WORK"' EXIT

# Karte: leer, Programm d60 + 59 SEQ-Dateien f01..f59 (1..59 Zeichen "0")
rm -rf card.img card.eep f
python3 "$R/petsd-sim.py" --new-sd card.img >/dev/null || exit 2
mkdir f
i=1
while [ $i -le 59 ]; do
    printf "%0${i}d" 0 > f/f$(printf %02d $i).seq
    i=$((i + 1))
done
printf '%s\n' \
    '10 fori=1to3:directoryu11:next' \
    '20 open15,11,15:input#15,a,b$,c,d:printa;b$;c;d:close15' \
    '30 print"#end"' > d60.bas
"$PETCAT" -w40 -l 0401 -o d60.prg -- d60.bas || exit 2
mcopy -i card.img@@1M d60.prg f/* ::/ || exit 2

BUS=dir60-$$
rm -f /dev/shm/simlink-$BUS
"$PETSDSIM" -p -e card.eep "$ELF" card.img $BUS > drive.log 2>&1 &
D=$!
sleep 0.5
XVFB=
[ -z "$DISPLAY" ] && command -v xvfb-run >/dev/null && XVFB="xvfb-run -a"
timeout 1200 $XVFB "$XPET" -default -seed 1 -directory "$VICE/data" +sound -model 8032 \
    -drive8type 0 +busdevice8 -ieeesimlink $BUS -warp -limitcycles 45000000 \
    -screenlog screen.log -screenlogfull -screenexit \
    -keybuf "fori=1to${DELAY:-9000}:next:dload\"d60\",u11\\nrun\\n" > xpet.log 2>&1
X=$?
wait $D
# xvfb-run ersetzt den Ausgang manchmal durch einen eigenen Aufraeumfehler
# (5); massgeblich ist die exit-Zeile, die xpet ins Protokoll schreibt
E=$(sed -n 's/^@[0-9]* exit \([0-9]*\).*/\1/p' screen.log | tail -1)
[ -n "$E" ] && X=$E

# letzter Bildschirm
awk '/^@[0-9]+ screen/{n=NR} {l[NR]=$0} END{for(i=n;i<=NR;i++)print l[i]}' \
    screen.log > last.txt
cat last.txt
if [ $X = 3 ]; then
    if grep -qi 'device not present error in  *10' last.txt; then
        if [ $KNOWN = 1 ]; then
            echo "run-dir60: bekannter Abbruch ?DEVICE NOT PRESENT in 10 (erwartet, -k)"
            exit 0
        fi
        echo "run-dir60: FEHLER - bekannter Abbruch ?DEVICE NOT PRESENT in 10 (mit -k erlaubt)"
        exit 1
    fi
    echo "run-dir60: FEHLER (BASIC-Fehler)"
    exit 1
fi
if grep -q '^| #end' last.txt && grep -q '^|  0 ok' last.txt; then
    echo "run-dir60: bestanden"
    exit 0
fi
echo "run-dir60: FEHLER (kein \"#end\" mit \"0 ok\", xpet Ausgang $X)"
exit 1
