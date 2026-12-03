#!/bin/bash
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

# Starts one OAI nrUE over rfsimulator. Each StatefulSet pod is one UE; the pod ordinal
# picks its subscriber, as UE n does in the TOSSI harness rfsim_multi_ue.sh:
#   IMSI = printf(IMSI_FORMAT, IMSI_BASE + ordinal + 1)
# Once the PDU session is up, sets the tunnel MTU and the configured routes.
#
# nr-uesoftmodem is exec'd, so the init process (catatonit) delivers SIGTERM straight to
# it and it deregisters from the core before exiting.

set -euo pipefail

log() { echo "[$(date +'%Y-%m-%d %H:%M:%S')] [entrypoint] $*"; }

ordinal=${POD_NAME##*-}
if ! [[ "$ordinal" =~ ^[0-9]+$ ]]; then
    log "cannot take a UE number from pod name '$POD_NAME'"
    exit 1
fi
ue=$((IMSI_BASE + ordinal + 1))
# shellcheck disable=SC2059 # the format comes from values (subscriber.imsiFormat)
imsi=$(printf "$IMSI_FORMAT" "$ue")
log "UE $ue: imsi $imsi, gNB rfsim server ${RFSIM_SERVER_ADDR}:${RFSIM_SERVER_PORT}"
if [ "${ATTACH_STAGGER:-0}" -gt 0 ] && [ "$ordinal" -gt 0 ]; then
    log "waiting $((ordinal * ATTACH_STAGGER)) s before attaching (attachStagger)"
    touch /tmp/ue-waiting  # the liveness probe leaves a waiting UE alone
    sleep $((ordinal * ATTACH_STAGGER))
    rm -f /tmp/ue-waiting
fi

# The tunnel needs /dev/net/tun; most runtimes allow it in the device cgroup without
# creating the node.
if [ ! -c /dev/net/tun ]; then
    mkdir -p /dev/net
    mknod /dev/net/tun c 10 200
    log "created /dev/net/tun"
fi

args=(-r "$PRB" --numerology "$NUMEROLOGY" --band "$BAND" -C "$FREQUENCY" --ssb "$SSB"
      --rfsim --rfsimulator.serveraddr "$RFSIM_SERVER_ADDR"
      --rfsimulator.serverport "$RFSIM_SERVER_PORT"
      --uecap_file "$UECAP_FILE"
      --uicc0.imsi "$imsi"
      --uicc0.nssai_sst "$NSSAI_SST" --uicc0.pdu_sessions.[0].nssai_sst "$NSSAI_SST"
      --uicc0.pdu_sessions.[0].dnn "$DNN")
if [ -n "${UE_KEY:-}" ]; then args+=(--uicc0.key "$UE_KEY"); fi
if [ -n "${UE_OPC:-}" ]; then args+=(--uicc0.opc "$UE_OPC"); fi
if [ -n "${NSSAI_SD:-}" ]; then
    args+=(--uicc0.nssai_sd "$NSSAI_SD" --uicc0.pdu_sessions.[0].nssai_sd "$NSSAI_SD")
fi

# Apply MTU and routes every time a PDU session (re)establishes the tunnel address.
configure_tunnel() {
    # Runs for the life of the pod: a lookup failing before the tunnel exists must not end it.
    set +e +o pipefail
    local applied=""
    while true; do
        local addr
        addr=$(ip -4 -o addr show oaitun_ue1 2>/dev/null | awk '{print $4}' | cut -d/ -f1)
        if [ -n "$addr" ] && [ "$addr" != "$applied" ]; then
            ip link set oaitun_ue1 mtu "$TUNNEL_MTU" || log "could not set tunnel MTU"
            for route in ${TUNNEL_ROUTES}; do
                ip route replace "$route" dev oaitun_ue1 || log "could not route $route"
            done
            log "PDU session up: oaitun_ue1 $addr, mtu $TUNNEL_MTU${TUNNEL_ROUTES:+, routes $TUNNEL_ROUTES}"
            applied=$addr
        elif [ -z "$addr" ]; then
            applied=""
        fi
        sleep 1
    done
}
configure_tunnel &

# EXTRA_ARGS is a newline-separated list (one argument per line) from extraArgs.
if [ -n "${EXTRA_ARGS:-}" ]; then
    mapfile -t extra <<< "$EXTRA_ARGS"
    args+=("${extra[@]}")
fi

if [ -f /etc/entrypoint/ue.conf ]; then args=(-O /etc/entrypoint/ue.conf "${args[@]}"); fi

cd /opt/oai-nr-ue
log "exec nr-uesoftmodem ${args[*]}"
exec nr-uesoftmodem "${args[@]}"
