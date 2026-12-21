#!/bin/sh
# run-ifc.sh - Prueftest petSD2: Fehlerkanal und erster Zugriff nach IFC
# (Reset des PET); Gegenstueck zu petsdsim/test/run-ifc.sh
#
#   FW=... test/run-ifc.sh [-a]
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
#   alt (-a, bis 1.3.2):        73,... (Versionsmeldung) nach IFC
# In beiden Faellen muss das Geraet antworten (kein ?DEVICE NOT PRESENT).
#
# Eingabe nach dem Reset per Tracepoint auf den JAM-Befehl ($033A) und
# Monitor-Befehl "keybuf" (haelt die Emulation nicht an, Begruendung siehe
# petsdsim/test/run-ifc.sh). Testregeln: -seed 1, kein emuliertes Laufwerk,
# Laeufe nacheinander.
#
# Umgebung: wie env.sh (VICE, FW, PSD2SIM, WORK), dazu PSD2ARGS (z. B.
# "-b dip40"), DELAY (Warteschleife vor dem ersten Zugriff, Vorgabe 9000;
# reicht auch fuer das Startbild der DIP40-Fassung), KEEP=1 (Arbeits-
# verzeichnis behalten).
T=$(cd "$(dirname "$0")" && pwd)
SIM=$(cd "$T/.." && pwd)
OLD=0
[ "$1" = "-a" ] && { OLD=1; shift; }
WORK0=${WORK:-/tmp/psd}
. "$SIM/env.sh"
XPET=$VICE/src/xpet
for f in "$FW" "$PSD2SIM" "$XPET" "$WORK0/sd.img"; do
    [ -f "$f" ] || { echo "run-ifc: $f fehlt"; exit 2; }
done

D=$(mktemp -d /tmp/ifc.XXXXXX)
cd "$D" || exit 2
[ -n "$KEEP" ] || trap 'rm -rf "$D"' EXIT
cp "$WORK0/sd.img" card.img

# vor dem Reset (-keybuf): Fehler erzeugen, nicht lesen, JAM -> Reset
PRE="fori=1to${DELAY:-9000}:next\\n1 open15,11,15:print#15,\"zz\":close15\\n2 poke826,2:sys826\\nrun\\n"
# nach dem Reset (Monitor, Tracepoint auf den JAM-Befehl)
cat > mon.txt <<'EOF'
trace 033a
command 1 "keybuf 1 open15,11,15:input#15,a,b$,c,d:printa;b$\\n2 close15:printchr$(35)chr$(69)chr$(78)chr$(68)\\nrun\\n"
EOF

BUS=ifc2-$$
rm -f /dev/shm/simlink-$BUS
timeout 1200 "$PSD2SIM" $PSD2ARGS -s card.img "$FW" $BUS > drive.log 2>&1 &
B=$!
sleep 0.5
timeout 1200 "$XPET" -default -seed 1 -directory "$VICE/data" +sound \
    -model 8032 -drive8type 0 +busdevice8 -ieeesimlink $BUS -warp \
    -jamaction 3 -moncommands mon.txt \
    -limitcycles 45000000 -screenlog screen.log -screenlogfull -screenexit \
    -keybuf "$PRE" > xpet.log 2>&1
wait $B

awk '/^@[0-9]+ screen/{n=NR} {l[NR]=$0} END{for(i=n;i<=NR;i++)print l[i]}' \
    screen.log > last.txt
grep -q 'JAM at \$033A' xpet.log || { echo "run-ifc: kein Reset (JAM fehlt)"; cat last.txt; exit 1; }
got=$(sed -n 's/^| *\([0-9][0-9]*\) \([a-z0-9]*\).*/\1 \2/p' last.txt | tail -1)
if [ $OLD = 1 ]; then ok=$(echo "$got" | grep -c '^73 '); else ok=$([ "$got" = "31 syntax" ] && echo 1 || echo 0); fi
if grep -q '^| #end' last.txt && [ "$ok" = 1 ]; then
    echo "run-ifc: bestanden ($got)"
    exit 0
fi
[ $OLD = 1 ] && want="73 ..." || want="31 syntax"
echo "run-ifc: FEHLER - erwartet '$want', erhalten '$got'"
cat last.txt
exit 1
