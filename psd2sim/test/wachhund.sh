#!/bin/sh
# Wachhund fuer laufende Tests: endet (und meldet sich damit), sobald sich
# die angegebenen Dateien N Sekunden lang nicht mehr aendern oder kein
# Testlauf mehr laeuft. Aufruf: wachhund.sh <sekunden> <datei>...
n=$1; shift; alt=""; still=0
while pgrep -f run-relay.sh >/dev/null; do
  neu=$(stat -c %s.%Y "$@" 2>/dev/null | tr '\n' ' ')
  if [ "$neu" = "$alt" ]; then still=$((still + 1)); else still=0; alt=$neu; fi
  if [ $still -ge $n ]; then
    echo "$(date +%T) STILLSTAND seit $n s:"; ls -la --time-style=+%T "$@"; exit 1
  fi
  sleep 1
done
echo "$(date +%T) Testlauf beendet"
