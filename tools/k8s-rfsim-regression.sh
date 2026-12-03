#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
# rfsim regression on Kubernetes: install the testbed (gNB, or CU + DU with -s) against each
# core, then attach 1, 4 and 8 OAI nrUEs with ping and iperf3 through every tunnel
# (tools/k8s-e2e.sh), run `helm test` at 8 UEs, and report restarts and log errors.
#   open5gs  Open5GS in namespace open5gs (examples/open5gs), pod-network mode
#   oai      OAI CN5G docker compose on the node, host-network mode, namespace default
#
# Usage: tools/k8s-rfsim-regression.sh [-s] [-i image_tag] [-c "open5gs oai"]
#   -s  split gNB: tossi-ran-cu (ocu) and tossi-ran-du (odu) joined over F1 (values-cu-du.yaml)
# Run from the project root on the node, with helm and kubectl. Exit status: 0 when all PASS.

set -uo pipefail
TAG=ubuntu-24.04-avx2-0fc9ea0
CORES="open5gs oai"
SPLIT=0
while getopts "si:c:h" opt; do
    case $opt in
    s) SPLIT=1 ;;
    i) TAG=$OPTARG ;;
    c) CORES=$OPTARG ;;
    *) sed -n '2,11p' "$0"; exit 2 ;;
    esac
done
TB=charts/tossi-ran-rfsim-testbed
fails=0

health() {  # health <namespace> <deployment> <log file>
    local ns=$1 d=$2 log=$3
    echo "$d restarts: $(kubectl -n "$ns" get pod -l "app.kubernetes.io/instance=rfsim,app.kubernetes.io/name=${d#rfsim-}" \
        -o jsonpath='{.items[0].status.containerStatuses[0].restartCount}')"
    kubectl -n "$ns" exec "deploy/$d" -- sh -c "du -h $log | cut -f1 | sed 's/^/  log size: /'; \
        grep -E '\[E\]' $log | cut -c1-200 | sort | uniq -c | sort -rn | head -5 | sed 's/^/  E: /'; \
        grep -E '\[W\]' $log | sed -E 's/^[^ ]+ //' | cut -c1-140 | sort | uniq -c | sort -rn | head -6 | sed 's/^/  W: /'"
}

run_core() {
    local core=$1 ns args=() e2e_dn
    if [ "$core" = open5gs ]; then
        ns=open5gs
        local amf dn
        amf=$(kubectl -n $ns get svc open5gs-amf-ngap -o jsonpath='{.spec.clusterIP}')
        dn=$(kubectl -n $ns get pod -l app.kubernetes.io/name=iperf-server -o jsonpath='{.items[0].status.podIP}')
        args=(-f examples/open5gs/testbed-values.yaml --set "global.core.amfAddr=$amf" --set "tests.dataNetwork=$dn")
        e2e_dn=(-D "$dn")
    else
        ns=default; e2e_dn=(-e oai-ext-dn)
    fi
    if [ "$SPLIT" = 1 ]; then
        args=(-f "$TB/values-cu-du.yaml" "${args[@]}" --set "cu.image.tag=$TAG" --set "du.image.tag=$TAG")
    else
        args+=(--set "gnb.image.tag=$TAG")
    fi
    echo "######## core $core (namespace $ns), $([ "$SPLIT" = 1 ] && echo "CU + DU" || echo gNB), image $TAG  $(date -u +%T)"
    helm uninstall rfsim -n $ns --wait >/dev/null 2>&1; kubectl -n $ns delete pod rfsim-e2e-test --ignore-not-found >/dev/null
    helm install rfsim $TB -n $ns "${args[@]}" 2>&1 | grep -E "^STATUS|Error"
    for d in $([ "$SPLIT" = 1 ] && echo rfsim-cu rfsim-du || echo rfsim-gnb); do
        kubectl -n $ns rollout status deploy/$d --timeout=300s | tail -1
    done
    for n in 1 4 8; do
        echo "#### $core: $n UEs"
        [ "$n" -gt 1 ] && helm upgrade rfsim $TB -n $ns --reset-then-reuse-values --set ue.replicaCount=$n >/dev/null
        tools/k8s-e2e.sh -n $ns -r rfsim "${e2e_dn[@]}" -t 12 || fails=$((fails + 1))
    done
    echo "#### $core: helm test at 8"
    helm test rfsim -n $ns --logs --timeout 10m 2>&1 | sed -n '/POD LOGS/,/PASS\|FAIL/p' | grep -E "PASS|FAIL" || fails=$((fails + 1))
    echo "#### $core: health"
    if [ "$SPLIT" = 1 ]; then
        health $ns rfsim-cu /var/log/tossi-ran/cu.log
        health $ns rfsim-du /var/log/tossi-ran/du.log
    else
        health $ns rfsim-gnb /var/log/tossi-ran/gnb.log
    fi
    helm uninstall rfsim -n $ns --wait >/dev/null 2>&1
    kubectl -n $ns delete pod rfsim-e2e-test --ignore-not-found >/dev/null
    echo "uninstalled rfsim from $ns $(date -u +%T)"
}

for c in $CORES; do run_core "$c"; done
echo
if [ "$fails" -eq 0 ]; then echo "PASS: rfsim regression ($CORES)"; else echo "FAIL: $fails check(s)"; fi
[ "$fails" -eq 0 ]
