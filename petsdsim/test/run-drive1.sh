#!/bin/sh
# run-drive1.sh - Prueftest petSD+: Blockbefehle (U1, B-A) auf Laufwerk 0
# und 1 eines Geraets mit nur einem Laufwerk (8032)
#
#   test/run-drive1.sh [-a] [firmware.elf]
#
# Ausgang 0 = bestanden, 1 = Fehler, 2 = Aufbau/Werkzeuge fehlen.
#
# Gegenstueck zu psd2sim/test/run-drive1.sh (petSD2), gleiche Befehle:
#   A ohne NODISKEMU.CFG, CD:T.D64 vorher  -> Laufwerk 1 = Laufwerk 0, alles 0
#   B nur "11:0 = /T.D64"                  -> Laufwerk 1: 74,DRIVE NOT READY
#   C "11:0" und "11:1 = /T.D64"           -> alles 0
# B gilt ab AndyG "Multi-drive: drive 1 of a single drive also fails for
# block commands" (1.3.3); 1.3.2 meldet dort still 0 und schreibt bzw.
# belegt auf Laufwerk 0. -a erwartet dieses alte Verhalten (Gegenprobe).
#
# Bewertet wird je Fall der letzte Bildschirm aus xpet -screenlogfull:
# vier Zeilen "u1 dr0 / u1 dr1 / b-a dr1 / b-a dr0" mit der Fehlernummer,
# dann "#end". FAELLE="A B C" waehlt die Faelle. Vor dem LOAD wartet
# eine Schleife (DELAY, Vorgabe 9000 wie run-dir60), bis der petSD+ bereit ist.
#
# Testregeln (docufolder testregeln/vice-testlaeufe.md): -seed 1, kein
# emuliertes Laufwerk (Wobble ohne Belang), Laeufe nacheinander.
# Umgebung wie run-dir60.sh (VICE, PETSDSIM, WORK, KEEP=1).

T=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$T/../.." && pwd)
OLD=0
[ "$1" = "-a" ] && { OLD=1; shift; }
ELF=${1:-$R/firmware/NODISKEMU-petSD+.elf}
VICE=${VICE:-$R/vice-simlink/vice}
PETSDSIM=${PETSDSIM:-$R/petsdsim/petsdsim}
PETCAT=$VICE/src/tools/petcat/petcat
C1541=$VICE/src/c1541
XPET=$VICE/src/xpet
for f in "$ELF" "$PETSDSIM" "$PETCAT" "$C1541" "$XPET"; do
    [ -f "$f" ] || { echo "run-drive1: $f fehlt"; exit 2; }
done
command -v mcopy >/dev/null || { echo "run-drive1: mcopy (mtools) fehlt"; exit 2; }
case $ELF in /*) ;; *) ELF=$(pwd)/$ELF ;; esac

WORK=${WORK:-$(mktemp -d /tmp/drive1.XXXXXX)}
mkdir -p "$WORK" && cd "$WORK" || exit 2
[ -n "$KEEP" ] || trap 'rm -rf "$WORK"' EXIT

# Programm wie psd2sim/test/drive1.bas, Ende mit "#end" fuer -screenexit;
# Zeile 15 (CD) nur in Fall A
body() {
    printf '%s\n' \
        '10 open15,11,15' \
        "$1" \
        '20 open2,11,2,"#"' \
        '25 gosub100' \
        '30 print#15,"u1 2 0 18 0":print"u1 dr0";:gosub100' \
        '40 print#15,"u1 2 1 18 0":print"u1 dr1";:gosub100' \
        '50 print#15,"b-a 1 1 1":print"b-a dr1";:gosub100' \
        '60 print#15,"b-a 0 1 2":print"b-a dr0";:gosub100' \
        '70 close2:close15:print"#end":end' \
        '100 input#15,a,b$,c,d:printa;b$;c;d:return'
}
body '15 print#15,"cd:t.d64":input#15,a,b$,c,d:print"cd";a;b$' > drive1cd.bas
body '' > drive1.bas
"$PETCAT" -w40 -l 0401 -o drive1cd.prg -- drive1cd.bas || exit 2
"$PETCAT" -w40 -l 0401 -o drive1.prg -- drive1.bas || exit 2
"$C1541" -format "t,01" d64 t.d64 -write drive1.prg u1test >/dev/null 2>&1 || exit 2

# erwartete Fehlernummern: u1 dr0, u1 dr1, b-a dr1, b-a dr0
expect() {
    case $1 in
        B) [ $OLD = 1 ] && echo "0 0 0 0" || echo "0 74 74 0" ;;
        *) echo "0 0 0 0" ;;
    esac
}

RC=0
for f in ${FAELLE:-A B C}; do
    rm -rf card.img card.eep cfg.txt screen.log
    python3 "$R/petsd-sim.py" --new-sd card.img >/dev/null || exit 2
    mcopy -i card.img@@1M t.d64 ::/T.D64 || exit 2
    case $f in
        A) mcopy -i card.img@@1M drive1cd.prg ::/u1test.prg || exit 2 ;;
        B) printf '11:0 = /T.D64\r\n' > cfg.txt ;;
        C) printf '11:0 = /T.D64\r\n11:1 = /T.D64\r\n' > cfg.txt ;;
    esac
    [ -f cfg.txt ] && { mcopy -i card.img@@1M cfg.txt ::/NODISKEMU.CFG || exit 2; }

    BUS=drive1-$$-$f
    rm -f /dev/shm/simlink-$BUS
    "$PETSDSIM" -p -e card.eep "$ELF" card.img $BUS > drive-$f.log 2>&1 &
    D=$!
    sleep 0.5
    XVFB=
    [ -z "$DISPLAY" ] && command -v xvfb-run >/dev/null && XVFB="xvfb-run -a"
    timeout 600 $XVFB "$XPET" -default -seed 1 -directory "$VICE/data" +sound \
        -model 8032 -drive8type 0 +busdevice8 -ieeesimlink $BUS -warp \
        -limitcycles 45000000 -screenlog screen.log -screenlogfull -screenexit \
        -keybuf "fori=1to${DELAY:-9000}:next:load\"u1test*\",11\\nrun\\n" \
        > xpet-$f.log 2>&1
    wait $D
    awk '/^@[0-9]+ screen/{n=NR} {l[NR]=$0} END{for(i=n;i<=NR;i++)print l[i]}' \
        screen.log > last-$f.txt
    got=$(for k in "u1 dr0" "u1 dr1" "b-a dr1" "b-a dr0"; do
              sed -n "s/^| $k *\([0-9]*\).*/\1/p" last-$f.txt | tail -1
          done | tr '\n' ' ' | sed 's/ $//')
    want=$(expect $f)
    if grep -q '^| #end' last-$f.txt && [ "$got" = "$want" ]; then
        echo "run-drive1 $f: ok ($got)"
    else
        echo "run-drive1 $f: FEHLER - erwartet $want, erhalten '${got}'"
        cat last-$f.txt
        RC=1
    fi
done
[ $RC = 0 ] && echo "run-drive1: bestanden" || echo "run-drive1: FEHLER"
exit $RC
