#!/bin/bash
# capture-awdl.sh: N seconds of frames on awdl0, then a summary by frame type.
#
# Why: the counters cannot tell "the Mac sends no Master Indication" from "the
# iPhone ignores the one it gets". Both show txDataAcked near 100% and an empty
# peer table. The frames on the wire settle it.
#
# tcpdump has no built-in duration limit on macOS, and `kill -INT` on a
# backgrounded one from a non-interactive shell leaves it writing, so the run is
# bounded with perl's alarm: SIGALRM ends tcpdump, and -U has already flushed.
#
# Usage: sudo wifi/scripts/capture-awdl.sh [seconds] [outfile]
set -uo pipefail

DUR=${1:-15}
OUT=${2:-/tmp/awdl-capture.pcap}
ERR=/tmp/awdl-capture.err

/bin/rm -f "$OUT" "$ERR"
/usr/bin/perl -e 'alarm shift; exec @ARGV' "$DUR" \
    /usr/sbin/tcpdump -i awdl0 -y IEEE802_11 -U -s 0 -w "$OUT" 2>"$ERR"
echo "capture rc=$?"

echo "=== tcpdump stderr ==="
/bin/cat "$ERR"
echo "=== size ==="
/bin/ls -l "$OUT" 2>/dev/null

echo "=== frame types ==="
/usr/sbin/tcpdump -r "$OUT" -n -e 2>/dev/null |
    /usr/bin/awk '{
        t = "other"
        for (i = 1; i <= NF; i++) {
            if ($i ~ /^Beacon$/) t = "Beacon"
            else if ($i ~ /^Action$/) t = "Action"
            else if ($i ~ /^Block$/) t = "BlockAck"
            else if ($i ~ /^QoS$/) t = "QoSData"
            else if ($i ~ /^Data$/) t = "Data"
            else if ($i ~ /^Probe$/) t = "Probe"
            else if ($i ~ /^Null$/) t = "Null"
            else if ($i ~ /^Acknowledgement$/) t = "Ack"
        }
        print t
    }' | /usr/bin/sort | /usr/bin/uniq -c | /usr/bin/sort -rn

echo "=== action frames, first 15 (src/dst/len) ==="
/usr/sbin/tcpdump -r "$OUT" -n -e 2>/dev/null | /usr/bin/grep -i "Action" | /usr/bin/head -15
