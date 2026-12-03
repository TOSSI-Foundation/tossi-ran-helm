#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
# Lets pods reach a 5G core running in docker on the same host, and the core reach the pods,
# without NAT in either direction. Needed when the gNB runs in k3s and OAI CN5G runs as the
# TOSSI docs describe (docker compose, network 192.168.70.128/26):
#
#   - Docker (29+) drops anything forwarded into a bridge network from outside it
#     (DOCKER: "! -i oai-cn5g -o oai-cn5g -j DROP"), so the gNB pod cannot reach the AMF/UPF.
#     DOCKER-USER is the chain Docker leaves to the user and evaluates first.
#   - flannel masquerades pod traffic leaving the pod network (with random source ports), and
#     Docker masquerades the core's traffic leaving its bridge. N3 must not be NATed: the gNB
#     announces its pod IP as its GTP-U address and the UPF sends downlink straight to it.
#
# Usage: sudo tools/core-pod-routing.sh [apply|remove]   (idempotent)
# Env:   POD_CIDR (default 10.42.0.0/16, k3s), CORE_CIDR (default 192.168.70.128/26, OAI CN5G)

set -euo pipefail

POD_CIDR=${POD_CIDR:-10.42.0.0/16}
CORE_CIDR=${CORE_CIDR:-192.168.70.128/26}
action=${1:-apply}

rules=(
    "filter DOCKER-USER -s $POD_CIDR -d $CORE_CIDR -j ACCEPT"
    "filter DOCKER-USER -s $CORE_CIDR -d $POD_CIDR -j ACCEPT"
    "nat POSTROUTING -s $POD_CIDR -d $CORE_CIDR -j RETURN"
    "nat POSTROUTING -s $CORE_CIDR -d $POD_CIDR -j RETURN"
)

for r in "${rules[@]}"; do
    read -r table chain spec <<<"$r"
    # shellcheck disable=SC2086 # spec is a list of iptables arguments
    if iptables -t "$table" -C "$chain" $spec 2>/dev/null; then
        [ "$action" = remove ] && iptables -t "$table" -D "$chain" $spec && echo "removed: $r"
    elif [ "$action" = apply ]; then
        iptables -t "$table" -I "$chain" 1 $spec && echo "added:   $r"
    fi
done
