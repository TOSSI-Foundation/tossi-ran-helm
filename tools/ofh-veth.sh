#!/bin/sh
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
# A fronthaul "cable" on one node, for testing split 7.2x without a NIC: a veth pair whose ends
# are the DU port (ofh-du, the gNB's ru_ofh network_interface) and the O-RU port (ofh-ru, the
# ru_emulator's). The MACs are the ones tossi-ran's values-split7_2-ru-emulator.yaml and the
# tossi-ran-ru-emulator chart's defaults use. Run as root on the node; not persistent across a
# reboot.
#
#   tools/ofh-veth.sh up | down | status
#
# MTU 9000 as on a real fronthaul link (both programs set it at start anyway). No IP address
# and IPv6 off, so nothing but eCPRI frames crosses the link.
set -eu

DU_IF=${DU_IF:-ofh-du}
RU_IF=${RU_IF:-ofh-ru}
DU_MAC=${DU_MAC:-02:00:00:00:00:01}
RU_MAC=${RU_MAC:-02:00:00:00:00:02}

case "${1:-status}" in
up)
    if ! ip link show "$DU_IF" >/dev/null 2>&1; then
        ip link add "$DU_IF" address "$DU_MAC" type veth peer name "$RU_IF" address "$RU_MAC"
    fi
    for i in "$DU_IF" "$RU_IF"; do
        sysctl -qw "net.ipv6.conf.$i.disable_ipv6=1"
        ip link set "$i" mtu 9000 up
    done
    ip -br link show "$DU_IF"
    ip -br link show "$RU_IF"
    ;;
down)
    # Deleting one end removes the pair.
    ip link del "$DU_IF" 2>/dev/null || true
    ;;
status)
    ip -d link show "$DU_IF" 2>/dev/null || echo "$DU_IF: absent (tools/ofh-veth.sh up)"
    ip -d link show "$RU_IF" 2>/dev/null || true
    ;;
*)
    echo "usage: $0 up|down|status" >&2
    exit 2
    ;;
esac
