#!/bin/bash
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
# Start srsue with the mounted ue.conf and the subscriber key and OPc from the environment.
# Once the PDU session is up (tun_srsue has an address), route TUNNEL_ROUTES through it.
set -euo pipefail

log() { echo "[$(date '+%F %T')] [entrypoint] $*"; }

# The tunnel needs /dev/net/tun; most runtimes allow it in the device cgroup without
# creating the node.
if [ ! -c /dev/net/tun ]; then
    mkdir -p /dev/net
    mknod /dev/net/tun c 10 200
    log "created /dev/net/tun"
fi

configure_tunnel() {
    # Runs for the life of the pod: a lookup failing before the tunnel exists must not end it.
    set +e
    local last=""
    while sleep 2; do
        local addr
        addr=$(ip -4 -o addr show tun_srsue 2>/dev/null | awk '{print $4}' | cut -d/ -f1)
        if [ -n "$addr" ] && [ "$addr" != "$last" ]; then
            for route in ${TUNNEL_ROUTES:-}; do
                ip route replace "$route" dev tun_srsue || log "could not route $route"
            done
            log "PDU session up: tun_srsue $addr${TUNNEL_ROUTES:+, routes $TUNNEL_ROUTES}"
            last=$addr
        fi
    done
}
configure_tunnel &

log "srsue: IMSI ${UE_IMSI}, gNB ${ZMQ_GNB_ADDR}"
exec srsue /etc/srsue/ue.conf --usim.k "${UE_KEY}" --usim.opc "${UE_OPC}" "$@"
