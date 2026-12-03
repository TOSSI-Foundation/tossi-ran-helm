#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
# End-to-end check of simulated UEs (an tossi-ran-rfsim-testbed release, or a srsue-zmq release),
# the Kubernetes counterpart of the TOSSI harness sweep (rfsim_multi_ue.sh): every UE pod
# must be Ready (registered, PDU session up), then ping and iperf3 run through each UE's
# tunnel to the data network, all UEs at once, and a per-UE and aggregate summary is printed.
#
# Run where kubectl reaches the cluster. iperf3 servers must listen on the data network at
# ports 5201..5200+N (one per UE); with -e the script starts them in that docker container,
# as the harness does for OAI CN5G's oai-ext-dn.
#
# Usage: tools/k8s-e2e.sh [-n namespace] [-r release] [-D dn_addr] [-e dn_container]
#                         [-t seconds] [-w wait_seconds]
# Exit status: 0 when every UE attached and carried traffic both ways, 1 otherwise.

set -euo pipefail

NS=default
RELEASE=rfsim
DN=192.168.70.135
DN_CONTAINER=""
DUR=10
WAIT=600

while getopts "n:r:D:e:t:w:h" opt; do
    case $opt in
    n) NS=$OPTARG ;;
    r) RELEASE=$OPTARG ;;
    D) DN=$OPTARG ;;
    e) DN_CONTAINER=$OPTARG ;;
    t) DUR=$OPTARG ;;
    w) WAIT=$OPTARG ;;
    *) sed -n '2,15p' "$0"; exit 2 ;;
    esac
done

k() { kubectl -n "$NS" "$@"; }
sel="app.kubernetes.io/instance=$RELEASE,app.kubernetes.io/component=ue"

sts=$(k get statefulset -l "$sel" -o jsonpath='{.items[0].metadata.name}')
want=$(k get statefulset "$sts" -o jsonpath='{.spec.replicas}')
echo "release $RELEASE in $NS: statefulset $sts, $want UE(s), data network $DN"

echo "waiting up to ${WAIT}s for $want UE(s) to attach (Ready = PDU session up)"
t0=$(date +%s)
while true; do
    ready=$(k get statefulset "$sts" -o jsonpath='{.status.readyReplicas}')
    ready=${ready:-0}
    # After a scale-down the removed UEs still count as ready while they deregister; measure
    # only once exactly $want UE pods exist.
    have=$(k get pods -l "$sel" --no-headers 2>/dev/null | wc -l | tr -d ' ')
    [ "$ready" -eq "$want" ] && [ "$have" -eq "$want" ] && break
    if [ $(($(date +%s) - t0)) -ge "$WAIT" ]; then
        echo "only $ready/$want UE(s) attached after ${WAIT}s"
        k get pods -l "$sel" -o wide
        exit 1
    fi
    sleep 5
done
echo "attached $ready/$want in $(($(date +%s) - t0))s"

pods=()
for ((i = 0; i < want; i++)); do pods+=("$sts-$i"); done

# The UE's tunnel: oaitun_ue1 (oai-nrue-rfsim) or tun_srsue (srsue-zmq).
TUN=$(k exec "${pods[0]}" -- sh -c "ls /sys/class/net | grep -E '^(oaitun_ue1|tun_srsue)\$' | head -1")
TUN=${TUN:-oaitun_ue1}
tun_ip() { k exec "$1" -- sh -c "ip -4 -o addr show $TUN | awk '{print \$4}' | cut -d/ -f1"; }

if [ -n "$DN_CONTAINER" ]; then
    # As the harness does; a server already on the port makes the new one exit.
    for ((i = 1; i <= want; i++)); do
        docker exec -d "$DN_CONTAINER" iperf3 -s -p $((5200 + i)) >/dev/null 2>&1 || true
    done
    sleep 1
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

declare -A ip
fail=0
echo
printf "  %-4s %-26s %-12s %s\n" ue pod tunnel "ping (5 pkts)"
for ((i = 0; i < want; i++)); do
    p=${pods[$i]}
    ip[$p]=$(tun_ip "$p")
    if res=$(k exec "$p" -- ping -c 5 -i 0.3 -W 5 -I "$TUN" "$DN" 2>&1 | tail -2 | tr '\n' ' '); then
        loss=$(grep -oE '[0-9.]+% packet loss' <<<"$res" || true)
        rtt=$(grep -oE '= [0-9.]+/[0-9.]+' <<<"$res" | cut -d/ -f2 || true)
        printf "  %-4s %-26s %-12s %s, avg %s ms\n" $((i + 1)) "$p" "${ip[$p]}" "$loss" "$rtt"
    else
        printf "  %-4s %-26s %-12s FAILED\n" $((i + 1)) "$p" "${ip[$p]}"
        fail=1
    fi
done

sweep() {
    local dir=$1 flag=$2 i p
    for ((i = 0; i < want; i++)); do
        p=${pods[$i]}
        k exec "$p" -- iperf3 -c "$DN" -p $((5201 + i)) -B "${ip[$p]}" -t "$DUR" $flag -J \
            >"$tmp/${dir}_$i.json" 2>"$tmp/${dir}_$i.err" &
    done
    wait || true
}

mbps() {
    python3 - "$1" "$2" <<'PY'
import json, sys
path, key = sys.argv[1], sys.argv[2]
try:
    print(f"{json.load(open(path))['end'][key]['bits_per_second'] / 1e6:.3f}")
except Exception:
    print("-")
PY
}

echo
echo "iperf3 ${DUR}s, all $want UE(s) at once: downlink, then uplink"
sweep dl -R
sweep ul ""

echo
printf "  %-4s %-26s %10s %10s\n" ue pod "DL Mbps" "UL Mbps"
dl_sum=0
ul_sum=0
for ((i = 0; i < want; i++)); do
    dl=$(mbps "$tmp/dl_$i.json" sum_received)
    ul=$(mbps "$tmp/ul_$i.json" sum_sent)
    printf "  %-4s %-26s %10s %10s\n" $((i + 1)) "${pods[$i]}" "$dl" "$ul"
    if [ "$dl" = "-" ] || [ "$ul" = "-" ]; then
        fail=1
        continue
    fi
    dl_sum=$(python3 -c "print($dl_sum + $dl)")
    ul_sum=$(python3 -c "print($ul_sum + $ul)")
done
printf "  %-31s %10.2f %10.2f\n" "aggregate" "$dl_sum" "$ul_sum"

echo
if [ "$fail" -eq 0 ]; then
    echo "PASS: $want/$want UE(s) attached, ping and iperf3 DL/UL through every tunnel"
else
    echo "FAIL: see the rows above; iperf3 errors are in each UE's stderr"
    for f in "$tmp"/*.err; do [ -s "$f" ] && { echo "--- $(basename "$f")"; cat "$f"; }; done
fi
exit "$fail"
