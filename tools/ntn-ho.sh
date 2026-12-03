#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
# LEO inter-gNB (inter-satellite) handover on Kubernetes from the TOSSI RAN images: the run of OCUDU-RAN's
# scripts/run_leo_ho_rfsim.sh (satellite 2 up at epoch + SAT2_AT s, handover at epoch + HO_AT s), with helm releases
# instead of processes and remote control's trigger_handover instead of the console "ho" line.
#
#   tools/ntn-ho.sh <OCUDU-RAN> <out_dir> [release prefix, default ntn]
#
# Releases: <p>-ue (oai-nrue-rfsim, the rfsimulator server), <p>-sat1 and <p>-sat2 (tossi-ran on the host network,
# N2/N3 on BIND1 / BIND2, remote control on 127.0.0.1:8011 / 8012) and <p>-tracker (leo-tracker, both gNB logs).
# BIND1 (default $BIND) and BIND2 are the two gNBs' N2/N3 addresses on the core's network of this node: BIND2 is added
# to CORE_IF (default: the interface toward $AMF) when missing, as scripts/run_leo_dualsat_rfsim.sh does. The core
# (AMF, PLMN, slice, DNN), images and UE subscriber come from the deploy agent's helpers (core, img, ueimg, sub) when it
# runs this, else the charts' defaults. Runs on the node: it reads the gNB logs there (sudo -n). Exit status 0 when the
# UE completed the handover onto satellite 2.
set -uo pipefail
H=$(cd "$(dirname "$0")/.." && pwd)
OCUDU=$1; OUT=$2; P=${3:-ntn}
# KIND=dualsat: both satellites serve the UE (positioning, scripts/run_leo_dualsat_rfsim.sh), no handover
KIND=${KIND:-ho}
LEAD=${LEAD:-12} SAT2_AT=${SAT2_AT:-$([ "$KIND" = dualsat ] && echo 90 || echo 120)} HO_AT=${HO_AT:-310}
BIND1=${BIND1:-${BIND:?set BIND (or BIND1): the node address facing the AMF}} BIND2=${BIND2:?set BIND2: a second address on that network}
CORE_IF=${CORE_IF:-$(ip -o route get "${AMF:?set AMF}" 2>/dev/null | sed -n 's/.* dev \([^ ]*\).*/\1/p')}
LOGS=${LOGS:-/var/lib/tossi-ran/logs}
DN=${PING_TARGET:-}  # empty: no ping, the handover is judged on the gNB logs
for f in core img ueimg sub; do type $f >/dev/null 2>&1 || eval "$f() { :; }"; done
mkdir -p "$OUT"
log1=$LOGS/$P-sat1/current/gnb.log log2=$LOGS/$P-sat2/current/gnb.log
ue=$P-ue-0
uexec() { kubectl exec "$ue" -- "$@"; }

ip -4 addr show "$CORE_IF" | grep -q " $BIND2/" || { echo "== adding $BIND2 to $CORE_IF for satellite 2"; sudo -n ip addr add "$BIND2/26" dev "$CORE_IF"; }
for s in sat1 sat2; do sudo -n install -d -o 1000 -g 1000 "$LOGS/$P-$s"; done

# the UE first: it is the rfsimulator server both gNBs dial, so the gNB configs need its pod IP
UE_IP=0.0.0.0 BIND1=$BIND1 BIND2=$BIND2 python3 "$H/tools/ntn-values.py" "$KIND" "$OCUDU" "$OUT" >/dev/null
echo "== UE (rfsimulator server)"
helm upgrade --install "$P-ue" "$H/charts/oai-nrue-rfsim" -f "$OUT/ue.yaml" --set fullnameOverride=$P-ue \
    --set rfsim.serverAddr=server $(core) $(ueimg image) $(sub subscriber) | grep STATUS
for _ in $(seq 60); do ip=$(kubectl get pod "$ue" -o jsonpath='{.status.podIP}' 2>/dev/null); [ -n "$ip" ] && break; sleep 2; done
[ -n "${ip:-}" ] || { echo "UE pod has no IP"; exit 1; }
# the epoch is stamped now: LEAD s ahead, for the moment the UE connects
UE_IP=$ip BIND1=$BIND1 BIND2=$BIND2 python3 "$H/tools/ntn-values.py" "$KIND" "$OCUDU" "$OUT" "$LEAD" >/dev/null
epoch=$(head -1 "$OUT/sat1.yaml" | awk '{print $3}'); e=$(date -u -d "$epoch" +%s)
wait_until() { while [ "$(date -u +%s)" -lt $((e + $1)) ]; do sleep 1; done; }
# Two gNBs side by side: each requests 2 CPUs (the chart's default, 6 = 6, leaves no room for a second one on a node
# that also runs the core) and may still use 6.
gnb() {  # n bind
    helm upgrade --install "$P-sat$1" "$H/charts/tossi-ran" -f "$OUT/sat$1.yaml" ${MLF:-} --set network.hostNetwork=true \
        --set network.bindAddress=$2 $(core) $(img image) --set persistence.enabled=true --set radio.rfsim.exposePort=false \
        --set resources.requests.cpu=2 --set resources.limits.cpu=6 \
        --set persistence.hostPath.path=$LOGS/$P-sat$1 | grep STATUS
}
echo "== epoch $epoch (UE $ip); satellite 1"
gnb 1 "$BIND1"
helm upgrade --install "$P-tracker" "$H/charts/leo-tracker" --set-file script="$OCUDU/scripts/leo_tracker.py" \
    --set "gnbLogs={$P-sat1/current/gnb.log,$P-sat2/current/gnb.log}" --set uePod=$ue | grep STATUS
for _ in $(seq 150); do uexec ip -4 -o addr show oaitun_ue1 >/dev/null 2>&1 && break; sleep 2; done
uexec ip -4 -o addr show oaitun_ue1 >/dev/null 2>&1 || { echo "== UE did not attach via satellite 1"; exit 1; }
echo "== UE attached via satellite 1: $(uexec ip -4 -o addr show oaitun_ue1 | awk '{print $4}')"
[ -n "$DN" ] && echo "   ping: $(uexec ping -I oaitun_ue1 -c 4 -W 5 "$DN" | tail -1)"

wait_until "$SAT2_AT"
echo "== T+${SAT2_AT}s: satellite 2"
gnb 2 "$BIND2"
for _ in $(seq 90); do sudo -n grep -qaE 'NG Setup Procedure" finished successfully' "$log2" 2>/dev/null && break; sleep 1; done
sudo -n grep -qaE 'NG Setup Procedure" finished successfully' "$log2" || { echo "== satellite 2 has no NG setup"; exit 1; }
echo "   satellite 2 up (NG setup)"
if [ "$KIND" = dualsat ]; then
    echo "== both satellites serve the UE: the core's LMF positions it from both (OAI CN5G: lmf num_gnb 2)"
    [ -n "$DN" ] && echo "   ping: $(uexec ping -I oaitun_ue1 -c 4 -W 5 "$DN" | tail -1)"
    exit 0
fi

wait_until "$HO_AT"
rnti=$(sudo -n grep -ao 'c-rnti=0x[0-9a-f]*' "$log1" | tail -1 | sed 's/.*0x//')
[ -n "$rnti" ] || { echo "no C-RNTI in $log1"; exit 1; }
echo "== T+${HO_AT}s: trigger_handover pci 1 -> 2, rnti 0x$rnti"
# stdlib WebSocket client (node's global WebSocket needs node 22; Ubuntu 22.04 ships 12)
python3 - "$rnti" <<'PY'
import base64, json, os, socket, struct, sys
try:
    s = socket.create_connection(("127.0.0.1", 8011), 5)
    s.sendall(b"GET / HTTP/1.1\r\nHost: 127.0.0.1:8011\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
              b"Sec-WebSocket-Key: " + base64.b64encode(os.urandom(16)) + b"\r\n\r\n")
    f = s.makefile("rb")
    if b" 101 " not in f.readline():
        raise OSError("no WebSocket upgrade")
    while f.readline() not in (b"\r\n", b""):
        pass
    msg = json.dumps({"cmd": "trigger_handover", "serving_pci": 1, "rnti": int(sys.argv[1], 16), "target_pci": 2, "plmn": "00101", "tac": 1}).encode()
    mask = os.urandom(4)
    hdr = bytes([0x81, 0x80 | len(msg)]) if len(msg) < 126 else bytes([0x81, 0x80 | 126]) + struct.pack(">H", len(msg))
    s.sendall(hdr + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(msg)))
    while True:  # server frames are unmasked; skip the metrics pushes ("cells")
        n = f.read(2)[1] & 0x7F
        n = struct.unpack(">H", f.read(2))[0] if n == 126 else struct.unpack(">Q", f.read(8))[0] if n == 127 else n
        data = f.read(n).decode(errors="replace")
        if '"cells"' not in data:
            print("   reply:", data[:200]); break
except socket.timeout:
    print("   no reply"); sys.exit(1)
except OSError as e:
    print("   cannot reach satellite 1 remote control:", e); sys.exit(1)
PY
for _ in $(seq 60); do sudo -n grep -qai rrcReconfigurationComplete "$log2" 2>/dev/null && break; sleep 1; done
if sudo -n grep -qai rrcReconfigurationComplete "$log2"; then
    echo "== HANDED OVER to satellite 2 (pci 2)"
    sudo -n grep -a -m4 -iE 'HandoverRequest|rrcReconfigurationComplete|Path Switch' "$log2" | cut -c1-170 | sed 's/^/   /'
    sleep 3
    [ -n "$DN" ] && echo "   ping via satellite 2: $(uexec ping -I oaitun_ue1 -c 6 -W 5 "$DN" | tail -2 | tr '\n' ' ')"
    exit 0
fi
echo "== handover did NOT complete"
sudo -n grep -aiE 'Handover|XNAP|rrcReconfiguration' "$log1" | tail -6 | cut -c1-170
sudo -n grep -aiE 'Handover|prach|UE created|timeout|xnap' "$log2" | tail -6 | cut -c1-170
exit 1
