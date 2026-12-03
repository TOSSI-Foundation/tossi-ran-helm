#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
# Inter-gNB (Xn) handover over the rfsimulator on Kubernetes, terrestrial: OCUDU-RAN's configs/gnb{1,2}_rfsim_ho_tossicore.yaml
# (one carrier, PCI 1 and 2, XnAP between them on the node's loopback) with this site's core. One OAI UE is the
# rfsimulator server both gNBs dial; it attaches through gNB 1, then gNB 2 comes up. The handover itself is the NMS's
# (TossiRAN, UE simulator, Handover: trigger_handover over the serving gNB's remote control, 127.0.0.1:8021 / 8022).
#
#   tools/rfsim-ho.sh <OCUDU-RAN> <out_dir> [release prefix, default ho]
#
# Releases: <p>-ue (oai-nrue-rfsim), <p>-gnb1 and <p>-gnb2 (tossi-ran on the host network, N2/N3 on BIND1 / BIND2).
# BIND1 (default $BIND) and BIND2 are the two gNBs' addresses on the core's network of this node; BIND2 is added to
# CORE_IF (default: the interface toward $AMF, with that interface's prefix length) when missing. The core needs NGAP
# Path Switch (TossiCore, Open5GS; not OAI CN5G). Exit status 0 once the UE is attached and gNB 2 is up.
set -uo pipefail
H=$(cd "$(dirname "$0")/.." && pwd)
OCUDU=$1; OUT=$2; P=${3:-ho}
BIND1=${BIND1:-${BIND:?set BIND (or BIND1): the node address facing the AMF}} BIND2=${BIND2:?set BIND2: a second free address on that network}
CORE_IF=${CORE_IF:-$(ip -o route get "${AMF:?set AMF}" 2>/dev/null | sed -n 's/.* dev \([^ ]*\).*/\1/p')}
for f in core img ueimg sub renew; do type $f >/dev/null 2>&1 || eval "$f() { :; }"; done
mkdir -p "$OUT"
ue=$P-ue-0

if ! ip -4 -o addr show "$CORE_IF" | grep -q " $BIND2/"; then
    len=$(ip -4 -o addr show "$CORE_IF" | awk -v b="$BIND1" '$4 ~ "^"b"/" {split($4, a, "/"); print a[2]}')
    echo "== adding $BIND2/${len:-32} to $CORE_IF for gNB 2"
    sudo -n ip addr add "$BIND2/${len:-32}" dev "$CORE_IF" || exit 1
fi
# the AMF host must answer BIND2: an address it holds itself (e.g. a Kubernetes LoadBalancer or external IP of its
# cluster) or filters looks free from here but gets no reply, and gNB 2's N2 then times out
if ! ping -c 2 -W 2 -I "$BIND2" "$AMF" >/dev/null 2>&1; then
    echo "== the AMF host $AMF does not answer from $BIND2 (it may use that address itself): set BIND2 to another free address"
    exit 1
fi

echo "== UE (rfsimulator server)"
helm upgrade --install "$P-ue" "$H/charts/oai-nrue-rfsim" --set fullnameOverride=$P-ue --set rfsim.serverAddr=server \
    $(core) $(ueimg image) $(sub subscriber) | grep STATUS
renew $P-ue  # a UE pod from an earlier run (e.g. one the core rejected) takes these settings
for _ in $(seq 60); do ip=$(kubectl get pod "$ue" -o jsonpath='{.status.podIP}' 2>/dev/null); [ -n "$ip" ] && break; sleep 2; done
[ -n "${ip:-}" ] || { echo "UE pod has no IP"; exit 1; }
UE_IP=$ip BIND1=$BIND1 BIND2=$BIND2 python3 "$H/tools/ntn-values.py" rfsim-ho "$OCUDU" "$OUT" >/dev/null || exit 1
gnb() {  # n bind; two gNBs side by side: 2 CPUs requested each, up to 6 used
    helm upgrade --install "$P-gnb$1" "$H/charts/tossi-ran" -f "$OUT/gnb$1.yaml" ${MLF:-} --set network.hostNetwork=true \
        --set network.bindAddress=$2 $(core) $(img image) --set radio.rfsim.exposePort=false \
        --set resources.requests.cpu=2 --set resources.limits.cpu=6 | grep STATUS
}
n2up() { kubectl logs -l app.kubernetes.io/instance=$P-gnb$1 --tail=-1 2>/dev/null | grep -q "Connection to AMF.*completed"; }

echo "== gNB 1 (PCI 1, N2/N3 $BIND1)"
gnb 1 "$BIND1"
for _ in $(seq 90); do n2up 1 && break; sleep 2; done
n2up 1 || { echo "== gNB 1 has no N2 to the AMF $AMF"; kubectl logs -l app.kubernetes.io/instance=$P-gnb1 --tail=15; exit 1; }
for _ in $(seq 150); do kubectl exec "$ue" -- ip -4 -o addr show oaitun_ue1 >/dev/null 2>&1 && break; sleep 2; done
kubectl exec "$ue" -- ip -4 -o addr show oaitun_ue1 >/dev/null 2>&1 || { echo "== UE did not attach through gNB 1"; kubectl logs "$ue" --tail=15; exit 1; }
echo "== UE attached through gNB 1: $(kubectl exec "$ue" -- ip -4 -o addr show oaitun_ue1 | awk '{print $4}')"

echo "== gNB 2 (PCI 2, N2/N3 $BIND2)"
gnb 2 "$BIND2"
for _ in $(seq 90); do n2up 2 && break; sleep 2; done
n2up 2 || { echo "== gNB 2 has no N2 to the AMF $AMF"; kubectl logs -l app.kubernetes.io/instance=$P-gnb2 --tail=15; exit 1; }
echo "== ready: hand the UE over on TossiRAN, UE simulator (Handover)"
