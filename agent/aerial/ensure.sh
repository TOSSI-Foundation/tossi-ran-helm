#!/bin/bash
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
#
# ensure.sh NODE: NVIDIA Aerial ready on NODE before the Aerial FAPI split goes on it (split72-fapi-aerial's first run
# line, kubectl on the selected cluster). Where Aerial is ready (installed earlier, by this or by hand) it only checks:
# seconds. Elsewhere it starts aerial-host.sh's install on the node (a systemd unit there: Aerial's kernel step reboots
# the node) and follows it, through the reboots, until ready or failed. A run while an install goes on joins it.
#
# Settings from the environment (the stack's): AERIAL_DIR AERIAL_TAG PROFILE ISOLCPUS FH_NIC AERIAL_IMPORT, AERIAL_TIMEOUT
# (seconds, default 3 h: the drivers and the SDK build take most of it).
set -euo pipefail
node=$1
here=$(cd "$(dirname "$0")" && pwd)
ns=tossi-ran
img=${PROBE_IMAGE:-docker.io/library/busybox:1.36}
S=/var/lib/tossi/aerial

# stdin -> bash in the node's host namespaces (a privileged busybox pod: nsenter into PID 1). The agent's only way onto
# a node, as node_pod in ran_agent.py.
onnode() {
    kubectl -n "$ns" run "tossi-aerial-$(date +%s%N | tail -c 9)" --image="$img" --restart=Never --rm -i --quiet \
        --pod-running-timeout=2m --overrides="$(cat <<EOF
{"spec": {"nodeName": "$node", "hostPID": true, "tolerations": [{"operator": "Exists"}], "automountServiceAccountToken": false,
  "containers": [{"name": "p", "image": "$img", "stdin": true, "stdinOnce": true,
    "command": ["nsenter", "-t", "1", "-m", "-u", "-i", "-n", "-p", "--", "bash", "-s"],
    "securityContext": {"privileged": true, "runAsUser": 0}}]}}
EOF
)"
}

kubectl get ns "$ns" >/dev/null 2>&1 || kubectl create ns "$ns" >/dev/null
# the L1 pod's runtimeClassName: the NVIDIA runtime aerial-host.sh adds to the node's containerd
kubectl get runtimeclass nvidia >/dev/null 2>&1 ||
    echo '{"apiVersion": "node.k8s.io/v1", "kind": "RuntimeClass", "metadata": {"name": "nvidia"}, "handler": "nvidia"}' | kubectl apply -f - >/dev/null
q() { printf '%q' "$1"; }
# the host script and its settings onto the node, then `start`: says ready, or starts (or joins) the install
{
    # written beside and renamed over: an install running the old script reads it as it goes (bash), a file rewritten in
    # place under it would run half of each
    echo "mkdir -p $S && cat > $S/aerial-host.sh.new <<'TOSSI_AERIAL_EOF'"
    cat "$here/aerial-host.sh"
    echo "TOSSI_AERIAL_EOF"
    echo "mv -f $S/aerial-host.sh.new $S/aerial-host.sh"
    echo "cat > $S/env <<'TOSSI_AERIAL_EOF'"
    for v in AERIAL_DIR AERIAL_TAG PROFILE ISOLCPUS FH_NIC; do [ -n "${!v:-}" ] && echo "$v=$(q "${!v}")"; done
    [ -n "${AERIAL_IMPORT:-}" ] && echo "IMPORT=$(q "$AERIAL_IMPORT")"
    echo "TOSSI_AERIAL_EOF"
    echo "bash $S/aerial-host.sh start"
} | onnode

# follow it: the state and the log's new lines, every 20 s; while the node reboots no pod runs there (said once)
t0=$(date +%s) seen=0 down=
while :; do
    if out=$(echo "cat $S/state; echo '--'; tail -n +$((seen + 1)) $S/log 2>/dev/null" | onnode 2>/dev/null); then
        [ -n "$down" ] && echo "ensure: $node is back" && down=
        state=${out%%$'\n'--*}
        new=${out#*$'\n'--$'\n'}; [ "$new" = "$out" ] && new=
        if [ -n "$new" ]; then printf '%s\n' "$new"; seen=$((seen + $(printf '%s\n' "$new" | wc -l))); fi
        case $state in
            ready)
                echo "ensure: Aerial is ready on $node"
                # the pods' hugepages: Aerial's kernel reserves them, the kubelet offers them after the reboot
                hp=$(kubectl get node "$node" -o jsonpath='{.status.allocatable.hugepages-1Gi}')
                case ${hp:-0} in 0|0Gi) echo "ensure: $node offers no hugepages-1Gi to pods (Aerial's kernel command line: HUGEPAGES)" >&2; exit 1 ;; esac
                echo "ensure: $node offers hugepages-1Gi $hp"
                exit 0 ;;
            failed*) echo "ensure: Aerial on $node: $state" >&2; exit 1 ;;
            reboot) echo "ensure: $node reboots into Aerial's kernel" ;;
        esac
    elif [ -z "$down" ]; then
        down=1; echo "ensure: $node does not answer (rebooting?): waiting"
    fi
    [ $(( $(date +%s) - t0 )) -lt "${AERIAL_TIMEOUT:-10800}" ] || { echo "ensure: Aerial not ready on $node after ${AERIAL_TIMEOUT:-10800} s (state: ${state:-?})" >&2; exit 1; }
    sleep 20
done
