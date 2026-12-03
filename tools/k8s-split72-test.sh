#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
# Check a split 7.2x gNB (tossi-ran, values-split7_2-ru-emulator.yaml) against the TOSSI RAN RU
# emulator (tossi-ran-ru-emulator) end to end over the fronthaul, without a radio:
#   - both pods Ready, no restarts; gNB connected to the AMF and its cell started
#   - eCPRI/O-RAN frames parsed cleanly at both ends (no corrupt messages)
#   - downlink C-plane and U-plane, uplink C-plane, and uplink U-plane all flowing
#   - the real PRACH preamble the emulator injects detected by the gNB on at least
#     MIN_PRACH percent of the PRACH occasions, and answered with a RAR
# The emulator sends no real Msg3, so random access stops there (msg3_nok counts up).
#
# Fronthaul timing (packets on time vs early/late at each end) is printed, not judged: it
# measures the node's real-time behaviour more than the gNB's. On a tuned host (isolated
# cores, real-time kernel) expect over 99.9% on time; on an untuned host, much less.
#
# Usage: tools/k8s-split72-test.sh [-n namespace] [-g gnb_or_du_release] [-c cu_release] [-r ru_release]
#                                  [-t seconds] [-o prach_occasions_per_second] [-p min_prach_percent]
# With -c the gNB is split: -g names the DU (fronthaul, cell, PRACH), -c the CU (N2, F1).
# Exit status: 0 on PASS.

set -euo pipefail

NS=default
GNB=gnb
RU=ru
CU=
DUR=30
OCC=100          # prach_config_index 159: one occasion per 10 ms frame
MIN_PRACH=90

while getopts "n:g:c:r:t:o:p:h" opt; do
    case $opt in
    n) NS=$OPTARG ;;
    g) GNB=$OPTARG ;;
    c) CU=$OPTARG ;;
    r) RU=$OPTARG ;;
    t) DUR=$OPTARG ;;
    o) OCC=$OPTARG ;;
    p) MIN_PRACH=$OPTARG ;;
    *) sed -n '2,20p' "$0"; exit 2 ;;
    esac
done

k() { kubectl -n "$NS" "$@"; }
fails=0
check() {  # check <ok?> <text>
    if [ "$1" = 1 ]; then printf '  ok    %s\n' "$2"; else printf '  FAIL  %s\n' "$2"; fails=$((fails + 1)); fi
}

gpod=$(k get pod -l "app.kubernetes.io/instance=$GNB" -o jsonpath='{.items[0].metadata.name}')
rpod=$(k get pod -l "app.kubernetes.io/instance=$RU" -o jsonpath='{.items[0].metadata.name}')
pods=("$gpod" "$rpod")
LOG=/var/log/tossi-ran/gnb.log
if [ -n "$CU" ]; then
    cpod=$(k get pod -l "app.kubernetes.io/instance=$CU" -o jsonpath='{.items[0].metadata.name}')
    pods+=("$cpod")
    LOG=/var/log/tossi-ran/du.log
    echo "CU $cpod, DU $gpod, RU emulator $rpod; measuring ${DUR}s"
else
    echo "gNB $gpod, RU emulator $rpod; measuring ${DUR}s"
fi
restarts() { k get pod "$1" -o jsonpath='{.status.containerStatuses[0].restartCount}'; }
declare -A r0
for p in "${pods[@]}"; do r0[$p]=$(restarts "$p"); done
sleep "$DUR"

echo "1. pods, N2$([ -n "$CU" ] && echo ", F1")"
same=1
for p in "${pods[@]}"; do
    ready=$(k get pod "$p" -o jsonpath='{.status.containerStatuses[0].ready}')
    check "$([ "$ready" = true ] && echo 1 || echo 0)" "$p Ready"
    [ "$(restarts "$p")" = "${r0[$p]}" ] || same=0
done
check "$same" "no restarts during the run ($(for p in "${pods[@]}"; do printf '%s %s ' "${p%%-*}" "$(restarts "$p")"; done)in total)"
glog=$(k logs "$gpod")
n2log=$glog
[ -n "$CU" ] && n2log=$(k logs "$cpod")
check "$(grep -q 'N2: Connection to AMF on .* completed' <<<"$n2log" && echo 1 || echo 0)" "$([ -n "$CU" ] && echo CU || echo gNB) connected to the AMF (N2)"
if [ -n "$CU" ]; then
    check "$(grep -q 'F1-C: Connection to CU-CP on .* completed' <<<"$glog" && echo 1 || echo 0)" "DU connected to the CU (F1-C)"
fi
check "$(grep -q '==== .* started ===' <<<"$glog" && echo 1 || echo 0)" "$([ -n "$CU" ] && echo DU || echo gNB) started: $(grep -m1 '^Cell pci' <<<"$glog" | cut -c1-90)"

# The last DUR one-second metric reports of the gNB, and the emulator's KPI rows.
glog_grep() { k exec "$gpod" -- sh -c "grep -E '$1' $LOG | tail -n $2"; }
sched=$(glog_grep 'Scheduler cell pci=.* metrics' "$DUR")
ofh=$(glog_grep 'OFH sector#0 metrics' "$DUR")
timing=$(glog_grep 'OFH timing metrics' 1)
kpi=$(k logs "$rpod" --since="${DUR}s" | grep '^| [0-9]' | tail -n "$DUR")
sum() { grep -o "$1=[0-9]*" | cut -d= -f2 | awk '{s+=$1} END {print s+0}'; }
# Emulator KPI column, counting from TIME=2: RX_ON_TIME 5, _EARLY 6, _LATE 7 (DL U-plane), 9-11 DL
# C-plane, 13-15 UL C-plane, RX_CORRUPT 18, TX_TOTAL 20.
col() { awk -F'|' -v c="$1" '{gsub(/ /,"",$c); s+=$c} END {print s+0}' <<<"$kpi"; }

echo "2. fronthaul frames"
corrupt_g=$(( $(sum nof_corrupted_msg <<<"$ofh") ))
check "$([ "$corrupt_g" -eq 0 ] && echo 1 || echo 0)" "gNB: no corrupt eCPRI or PRACH messages ($corrupt_g)"
check "$([ "$(col 18)" -eq 0 ] && echo 1 || echo 0)" "RU: no corrupt messages ($(col 18))"
dlu=$(( $(col 5) + $(col 6) + $(col 7) )); dlc=$(( $(col 9) + $(col 10) + $(col 11) ))
ulc=$(( $(col 13) + $(col 14) + $(col 15) )); rutx=$(col 20)
check "$([ "$dlu" -gt 0 ] && echo 1 || echo 0)" "RU received downlink U-plane ($dlu)"
check "$([ "$dlc" -gt 0 ] && echo 1 || echo 0)" "RU received downlink C-plane ($dlc)"
check "$([ "$ulc" -gt 0 ] && echo 1 || echo 0)" "RU received uplink C-plane ($ulc)"
grx=$(sum rx_total <<<"$ofh")
check "$([ "$rutx" -gt 0 ] && [ "$grx" -gt 0 ] && echo 1 || echo 0)" "RU sent uplink U-plane ($rutx), gNB received ($grx)"

echo "3. PRACH and random access"
pre=$(sum total_prach_preambles <<<"$sched")
secs=$(grep -c . <<<"$sched" || true)
want=$(( OCC * secs * MIN_PRACH / 100 ))
check "$([ "$secs" -gt 0 ] && [ "$pre" -ge "$want" ] && echo 1 || echo 0)" \
      "preambles detected: $pre in ${secs}s, at least $want needed ($MIN_PRACH% of $OCC/s)"
rars=$(glog_grep 'RAR: ra-rnti' $((OCC * DUR)) | grep -c . || true)
check "$([ "$rars" -gt 0 ] && echo 1 || echo 0)" "RARs scheduled ($rars in the last ${DUR}s worth of log)"

echo "timing (informational)"
pct() { [ "$2" -gt 0 ] && awk -v a="$1" -v b="$2" 'BEGIN {printf "%.1f%%", 100*a/b}' || echo n/a; }
echo "  RU, downlink U-plane on time: $(pct "$(col 5)" "$dlu")  (early $(col 6), late $(col 7))"
echo "  RU, downlink C-plane on time: $(pct "$(col 9)" "$dlc")  (early $(col 10), late $(col 11))"
echo "  RU, uplink C-plane on time:   $(pct "$(col 13)" "$ulc")  (early $(col 14), late $(col 15))"
gon=$(sum rx_on_time <<<"$ofh"); gea=$(sum rx_early <<<"$ofh"); gla=$(sum rx_late <<<"$ofh")
echo "  gNB, uplink U-plane on time:  $(pct "$gon" $((gon + gea + gla)))  (early $gea, late $gla; the emulator answers before air time, so early is expected)"
echo "  gNB timing worker: $(echo "$timing" | grep -o 'nof_skipped_symbols=[0-9]*\|symbol_notification_max_latency=[0-9.]*us' | tr '\n' ' ')"

echo
if [ "$fails" -eq 0 ]; then echo "PASS: split 7.2 fronthaul, PRACH and RAR end to end"; else echo "FAIL: $fails check(s)"; fi
[ "$fails" -eq 0 ]
