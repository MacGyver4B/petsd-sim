#!/bin/sh
# run-ifc.sh - Prueftest petSD+: Fehlerkanal und erster Zugriff nach IFC
# (Reset des PET)
#
#   test/run-ifc.sh [-a] [firmware.elf]
#
# Ausgang 0 = bestanden, 1 = Fehler, 2 = Aufbau/Werkzeuge fehlen.
#
# Ablauf (8032): Das Programm schickt einen ungueltigen Befehl ("zz",
# 31,SYNTAX ERROR), liest den Fehlerkanal nicht und loest dann ueber einen
# JAM-Befehl (POKE826,2:SYS826) mit -jamaction 3 einen Reset aus. Am PET
# haengt IFC am Reset; der simlink setzt IFC dabei (parallel_ext_reset).
# Nach dem Reset liest ein zweites Programm den Fehlerkanal.
#   neu (AndyG 0011, ab 1.3.3): 31,SYNTAX ERROR bleibt stehen - IFC setzt
#                               ein Laufwerk nicht zurueck
#   alt (-a, bis 1.3.2):        73,NODISKEMU... nach IFC
# In beiden Faellen muss das Geraet antworten (kein ?DEVICE NOT PRESENT).
#
# Eingabe nach dem Reset: VICE verwirft beim Reset den Rest von -keybuf.
# Deshalb legt ein Tracepoint auf den JAM-Befehl ($033A) per Monitor-Befehl
# "keybuf" die Eingabe fuer danach an (-moncommands). Ein Tracepoint haelt
# die Emulation nicht an; die Eingabe haengt nur an der Befehlsadresse und
# ist damit so reproduzierbar wie -keybuf. Nicht nachgebildet: ein Zugriff
# unmittelbar nach IFC (SuperPET 6809) - der PET bootet nach dem Reset rund
# 2 Mio. Takte, bevor er etwas eingeben kann.
#
# Testregeln (docufolder testregeln/vice-testlaeufe.md): -seed 1, kein
# emuliertes Laufwerk, Laeufe nacheinander. Umgebung wie run-dir60.sh
# (VICE, PETSDSIM, WORK, KEEP=1, DELAY).

T=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$T/../.." && pwd)
OLD=0
[ "$1" = "-a" ] && { OLD=1; shift; }
ELF=${1:-$R/firmware/NODISKEMU-petSD+.elf}
VICE=${VICE:-$R/vice-simlink/vice}
PETSDSIM=${PETSDSIM:-$R/petsdsim/petsdsim}
XPET=$VICE/src/xpet
for f in "$ELF" "$PETSDSIM" "$XPET"; do
    [ -f "$f" ] || { echo "run-ifc: $f fehlt"; exit 2; }
done
case $ELF in /*) ;; *) ELF=$(pwd)/$ELF ;; esac

WORK=${WORK:-$(mktemp -d /tmp/ifc.XXXXXX)}
mkdir -p "$WORK" && cd "$WORK" || exit 2
[ -n "$KEEP" ] || trap 'rm -rf "$WORK"' EXIT

rm -f card.img card.eep screen.log
python3 "$R/petsd-sim.py" --new-sd card.img >/dev/null || exit 2

# vor dem Reset (-keybuf): Fehler erzeugen, nicht lesen, JAM -> Reset
PRE="fori=1to${DELAY:-9000}:next\\n1 open15,11,15:print#15,\"zz\":close15\\n2 poke826,2:sys826\\nrun\\n"
# nach dem Reset (Monitor, Tracepoint auf den JAM-Befehl); "\\n" wird im
# Monitor zu "\n" und erst von keybuf zu RETURN, Zeilen unter 80 Zeichen
cat > mon.txt <<'EOF'
trace 033a
command 1 "keybuf 1 open15,11,15:input#15,a,b$,c,d:printa;b$\\n2 close15:printchr$(35)chr$(69)chr$(78)chr$(68)\\nrun\\n"
EOF

BUS=ifc-$$
rm -f /dev/shm/simlink-$BUS
"$PETSDSIM" -p -e card.eep "$ELF" card.img $BUS > drive.log 2>&1 &
D=$!
sleep 0.5
XVFB=
[ -z "$DISPLAY" ] && command -v xvfb-run >/dev/null && XVFB="xvfb-run -a"
timeout 600 $XVFB "$XPET" -default -seed 1 -directory "$VICE/data" +sound \
    -model 8032 -drive8type 0 +busdevice8 -ieeesimlink $BUS -warp \
    -jamaction 3 -moncommands mon.txt \
    -limitcycles 45000000 -screenlog screen.log -screenlogfull -screenexit \
    -keybuf "$PRE" > xpet.log 2>&1
wait $D

awk '/^@[0-9]+ screen/{n=NR} {l[NR]=$0} END{for(i=n;i<=NR;i++)print l[i]}' \
    screen.log > last.txt
grep -q 'JAM at \$033A' xpet.log || { echo "run-ifc: kein Reset (JAM fehlt)"; cat last.txt; exit 1; }
got=$(sed -n 's/^| *\([0-9][0-9]*\) \([a-z0-9]*\).*/\1 \2/p' last.txt | tail -1)
if [ $OLD = 1 ]; then want="73 nodiskemu"; else want="31 syntax"; fi
if grep -q '^| #end' last.txt && [ "$got" = "$want" ]; then
    echo "run-ifc: bestanden ($got)"
    exit 0
fi
echo "run-ifc: FEHLER - erwartet '$want', erhalten '$got'"
cat last.txt
exit 1
