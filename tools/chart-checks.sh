#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
# Offline checks of the charts, no cluster needed:
#   1. helm lint of every chart
#   2. every values file of tossi-ran (gNB) and tossi-ran-du renders, and tossi-ran-cu; the
#      manifests pass the Kubernetes schema
#      (kubeconform, when installed)
#   3. combinations the chart must refuse do fail, with the intended message
#   4. the binary for the chart (gnb, odu, ocu), in the image that config renders (each radio and
#      variant has its own TOSSI-RAN image), parses each rendered config (--dryrun), which catches
#      unknown options, wrong types and out-of-range values the way a real start would.
#      It does not open the radio: a config is marked "skip", not "ok", when the image lacks the
#      driver it names (UHD, ZeroMQ, DPDK), because such a gNB would fail at start
#
# Run from the project root on a host with helm (and docker, with the images pulled, for step 4).
# Usage: tools/chart-checks.sh [-i image]   (-i: one image for every config instead of each chart's own)
# Exit status: 0 when every check passed.

set -uo pipefail

IMAGE=""
while getopts "i:h" opt; do
    case $opt in
    i) IMAGE=$OPTARG ;;
    *) sed -n '2,13p' "$0"; exit 2 ;;
    esac
done

GNB=charts/tossi-ran
RU=charts/tossi-ran-ru-emulator
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
fails=0
ok()   { printf '  ok    %s\n' "$*"; }
bad()  { printf '  FAIL  %s\n' "$*"; fails=$((fails + 1)); }

# Every radio values file, rendered by its chart: "<chart> <values file> <binary> <extra args>".
# The gNB's hostNetwork profiles need network.bindAddress (N2/N3), the DU needs its CU.
HOSTNET="--set network.bindAddress=192.0.2.1"
F1="--set f1.cuAddr=cu-tossi-ran-cu-f1c"
PROFILES=()
for f in values.yaml values-zmq.yaml values-split8-b210.yaml values-split8-x310.yaml values-split8-n310.yaml \
         values-split7_2-dpdk.yaml values-split7_2-socket.yaml values-split7_2-ru-emulator.yaml; do
    case $f in *x310*|*n310*|*socket*|*ru-emulator*) h=$HOSTNET ;; *) h="" ;; esac
    PROFILES+=("tossi-ran $f gnb $h" "tossi-ran-du $f odu $F1")
done
PROFILES+=("tossi-ran-cu values.yaml ocu")
# dApps (the dapp image variant): rendered, and --dryrun in the dApp image when it is on this host
PROFILES+=("tossi-ran values-dapp-rfsim.yaml gnb" "tossi-ran-du values-dapp-rfsim.yaml odu $F1")

echo "1. helm lint"
for c in charts/tossi-ran charts/tossi-ran-cu charts/tossi-ran-du charts/tossi-ran-ru-emulator charts/srsue-zmq charts/oai-nrue-rfsim charts/tossi-ran-rfsim-testbed; do
    if out=$(helm lint "$c" $([ "$c" = charts/tossi-ran-du ] && echo "$F1") 2>&1); then ok "$c"; else bad "$c"; echo "$out" | sed 's/^/        /'; fi
done

echo "2. render each radio profile (gNB, DU) and the CU"
kc=$(command -v kubeconform || true)
for row in "${PROFILES[@]}"; do
    read -r chart f bin args <<<"$row"
    vf=()
    [ "$f" != values.yaml ] && vf=(-f "charts/$chart/$f")
    out="$TMP/$chart.$f"
    # shellcheck disable=SC2086
    if helm template x "charts/$chart" "${vf[@]}" $args > "$out.out" 2> "$out.err"; then
        if [ -n "$kc" ] && ! "$kc" -strict -summary -skip CustomResourceDefinition "$out.out" > "$out.kc" 2>&1; then
            bad "$chart $f: kubeconform"; sed 's/^/        /' "$out.kc"
        else
            ok "$chart $f"
        fi
        # The ConfigMap's config file, for step 4
        python3 - "$out.out" "$out.yml" "${chart#tossi-ran}" <<'EOF'
import sys, yaml
key = {"": "gnb", "-du": "du", "-cu": "cu"}[sys.argv[3]] + "-config.yml"
for d in yaml.safe_load_all(open(sys.argv[1])):
    if d and d.get("kind") == "ConfigMap" and key in (d.get("data") or {}):
        open(sys.argv[2], "w").write(d["data"][key])
EOF
    else
        bad "$chart $f: $(tail -1 "$out.err")"
    fi
done
for c in tossi-ran-ru-emulator srsue-zmq; do
    if helm template t "charts/$c" > "$TMP/$c.out" 2> "$TMP/$c.err"; then
        if [ -n "$kc" ] && ! "$kc" -strict -summary "$TMP/$c.out" > "$TMP/$c.kc" 2>&1; then
            bad "$c defaults: kubeconform"; sed 's/^/        /' "$TMP/$c.kc"
        else
            ok "$c defaults"
        fi
    else
        bad "$c: $(tail -1 "$TMP/$c.err")"
    fi
done

echo "3. refused combinations"
refuse() {  # refuse <expected message part> <helm template args...>
    local want=$1; shift
    if out=$(helm template t "$@" 2>&1); then
        bad "rendered, expected refusal: $*"
    elif grep -q -- "$want" <<<"$out"; then
        ok "refused: ${want}"
    else
        bad "refused with another message: $(tail -1 <<<"$out")"
    fi
}
refuse "radio.mode is zmq but config"              "$GNB" --set radio.mode=zmq
refuse "drives an O-RU (ru_ofh) but radio.mode"    "$GNB" -f "$GNB/values-split7_2-socket.yaml" $HOSTNET --set radio.mode=split8
refuse "needs securityContext.privileged"          "$GNB" -f "$GNB/values-split8-b210.yaml" --set securityContext.privileged=false
refuse "names a USB USRP"                          "$GNB" -f "$GNB/values-split8-b210.yaml" --set radio.split8.usb.enabled=false
refuse "names a network USRP"                      "$GNB" -f "$GNB/values-split8-x310.yaml" --set network.hostNetwork=false
refuse "neither network.bindAddress"               "$GNB" -f "$GNB/values-split8-x310.yaml"
refuse "set network.hostNetwork: true"             "$GNB" -f "$GNB/values-split7_2-socket.yaml" --set network.hostNetwork=false
refuse "needs runAsUser: 0"                        "$GNB" -f "$GNB/values-split7_2-socket.yaml" $HOSTNET --set podSecurityContext.runAsUser=1000
refuse "needs NET_RAW"                             "$GNB" -f "$GNB/values-split7_2-socket.yaml" $HOSTNET --set 'securityContext.capabilities.add={SYS_NICE}'
refuse "no hugepages"                              "$GNB" -f "$GNB/values-split7_2-dpdk.yaml" --set-json 'resources={"requests":{"cpu":4,"memory":"4Gi"},"limits":{"cpu":4,"memory":"4Gi"}}'
refuse "does not set serverport=4044"              "$GNB" --set radio.rfsim.port=4044
# --set splits at commas, so a config with device_args goes through a values file.
printf 'config:\n  gnb-config.yml: |-\n    ru_sdr:\n      device_driver: zmq\n      device_args: tx_port=tcp://*:2999,rx_port=tcp://ue:2001\n' > "$TMP/zmq-port.yaml"
refuse "does not bind tx_port"                     "$GNB" -f "$GNB/values-zmq.yaml" -f "$TMP/zmq-port.yaml"
refuse "set radio.zmq.ueAddr"                      "$GNB" -f "$GNB/values-zmq.yaml" --set radio.zmq.ueAddr=
refuse "radio.mode is \"split9\""                  "$GNB" --set radio.mode=split9
refuse "no CU to connect to"                       charts/tossi-ran-du
refuse "names a USB USRP"                          charts/tossi-ran-du -f charts/tossi-ran-du/values-split8-b210.yaml $F1 --set radio.split8.usb.enabled=false
refuse "set network.hostNetwork: true"             charts/tossi-ran-du -f charts/tossi-ran-du/values-split7_2-socket.yaml $F1 --set network.hostNetwork=false
refuse "neither network.bindAddress"               charts/tossi-ran-cu --set network.hostNetwork=true
refuse "set network.hostNetwork: true"             "$RU" --set network.hostNetwork=false
refuse "needs runAsUser: 0"                        "$RU" --set podSecurityContext.runAsUser=1000
refuse "zmq.gnbAddr"                               charts/srsue-zmq --set zmq.gnbAddr=gnb
refuse "must be 15 digits"                         charts/srsue-zmq --set subscriber.imsi=00101

echo "4. gnb / odu / ocu --dryrun on each rendered config (${IMAGE:-in the image each config renders})"
if ! command -v docker >/dev/null; then
    echo "  skipped: docker is not available here"
else
    for row in "${PROFILES[@]}"; do
        read -r chart f bin args <<<"$row"
        cfg="$TMP/$chart.$f.yml"
        [ -f "$cfg" ] || continue
        img=${IMAGE:-$(grep -oE 'image: "[^"]*/tossi-ran[^"]*"' "$TMP/$chart.$f.out" | head -1 | cut -d'"' -f2)}
        if ! docker image inspect "$img" >/dev/null 2>&1; then
            echo "  skip  $chart $f: image $img is not on this host (docker pull it)"
            continue
        fi
        # --dryrun passes even when the binary lacks the config's radio driver; the start then fails
        # with "Factory for radio type uhd not found". UHD and ZeroMQ are shared libraries of the binary.
        libs=$(docker run --rm --entrypoint ldd "$img" "/usr/local/bin/$bin" 2>&1)
        missing=""
        if [ "$bin" != ocu ]; then
            case $(sed -n 's/^ *device_driver: *\([a-z]*\).*/\1/p' "$cfg" | head -1) in
            uhd) grep -q libuhd <<<"$libs" || missing=UHD ;;
            zmq) grep -q libzmq <<<"$libs" || missing=ZeroMQ ;;
            esac
        fi
        if out=$(docker run --rm --cap-add SYS_NICE --cap-add IPC_LOCK --cap-add PERFMON \
                 -v "$cfg:/cfg.yml:ro" --entrypoint "/usr/local/bin/$bin" "$img" \
                 -c /cfg.yml --dryrun 2>&1); then
            if [ -n "$missing" ]; then
                echo "  skip  $chart $f: config parses, but this image has no $missing driver, so $bin could not start"
            else
                ok "$chart $f ($bin in ${img##*/})"
            fi
        elif grep -q "built without DPDK support" <<<"$out"; then
            echo "  skip  $chart $f: this image has no DPDK"
        else
            bad "$chart $f ($bin)"; echo "$out" | grep -v "^$" | tail -5 | sed 's/^/        /'
        fi
    done
fi

echo
if [ "$fails" -eq 0 ]; then echo "PASS: all chart checks"; else echo "FAIL: $fails check(s)"; fi
[ "$fails" -eq 0 ]
