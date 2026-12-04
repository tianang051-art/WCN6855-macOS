#!/bin/sh
# one-shot: dump the qwz evidence rails after a reboot (needs root for kernel messages)
exec > /tmp/qwz-dump.txt 2>&1

echo "=== uptime ==="
/usr/bin/uptime

echo "=== bootargs ==="
/usr/sbin/sysctl -n kern.bootargs

echo "=== health: ba (last 6) ==="
/usr/bin/log show --last 12m --predicate 'eventMessage CONTAINS "qwz: health: ba:"' --style compact 2>&1 | tail -6

echo "=== health: dp (last 4) ==="
/usr/bin/log show --last 12m --predicate 'eventMessage CONTAINS "qwz: health: dp:"' --style compact 2>&1 | tail -4

echo "=== health: rxgap (last 2) ==="
/usr/bin/log show --last 12m --predicate 'eventMessage CONTAINS "qwz: health: rxgap:"' --style compact 2>&1 | tail -2

echo "=== health: main (last 3) ==="
/usr/bin/log show --last 12m --predicate 'eventMessage CONTAINS "qwz: health: st="' --style compact 2>&1 | tail -3

echo "=== sentinel / dp / keepalive (last 20) ==="
/usr/bin/log show --last 12m --predicate 'eventMessage CONTAINS "qwz:"' --style compact 2>&1 | grep -v "health: ba\|health: dp\|health: rxgap" | tail -20

echo "=== done ==="
