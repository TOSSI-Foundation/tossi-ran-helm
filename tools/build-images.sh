#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
# Build the container images the charts use, from the root of this project, on an x86-64 host
# with docker (BuildKit) and internet access:
#   tossi-ran       localhost/tossi-ran:ubuntu-24.04-<avx2|avx512>-0fc9ea0
#                   gnb, ocu (CU), odu (DU) with rfsim, ZeroMQ, UHD and DPDK, plus ru_emulator
#   srsue-zmq       localhost/srsue-zmq:ubuntu-22.04-23.11       srsUE for radio.mode zmq
#   oai-nrue-rfsim  docker.io/adityagairola23/oai-nrue-rfsim:ubuntu-24.04-595e3af OAI nrUE for radio.mode rfsim (the chart's default)
#
# tossi-ran is built from kriish's OCUDU-RAN branch dev_26_10 at 0fc9ea0, which is not on
# GitHub: give a git repository that has it, or the bundle shipped with the handover
# (ocudu-ran-dev_26_10-0fc9ea0.bundle), which this script clones first.
#
# Usage: tools/build-images.sh -s <OCUDU-RAN repo or .bundle> [-k] [-m march] [image ...]
#   -s  OCUDU-RAN source (needed for tossi-ran)
#   -k  import each image into k3s after building (sudo k3s ctr images import)
#   -m  gcc -march for tossi-ran: x86-64-v3 (AVX2, default, the charts' default tag) or
#       x86-64-v4 (AVX-512 servers; tag ...-avx512-..., set image.tag to it)
#   image  any of tossi-ran srsue-zmq oai-nrue-rfsim (default: all three)
# Full builds take about an hour for tossi-ran (UHD, DPDK, OCUDU) on 12 cores.

set -euo pipefail
SRC=""
IMPORT=0
MARCH=x86-64-v3
while getopts "s:km:h" opt; do
    case $opt in
    s) SRC=$OPTARG ;;
    k) IMPORT=1 ;;
    m) MARCH=$OPTARG ;;
    *) sed -n '2,20p' "$0"; exit 2 ;;
    esac
done
shift $((OPTIND - 1))
IMAGES=("$@")
[ ${#IMAGES[@]} -eq 0 ] && IMAGES=(tossi-ran srsue-zmq oai-nrue-rfsim)
[ -f images/tossi-ran/Dockerfile ] || { echo "run from the project root" >&2; exit 2; }

import() {
    [ "$IMPORT" = 1 ] || return 0
    docker save "$1" | sudo k3s ctr images import -
}

for img in "${IMAGES[@]}"; do
    case $img in
    tossi-ran)
        [ -n "$SRC" ] || { echo "tossi-ran needs -s <OCUDU-RAN repo or bundle>" >&2; exit 2; }
        ctx=$SRC
        if [ -f "$SRC" ]; then          # a git bundle: clone it next to the build
            ctx=$(mktemp -d)/OCUDU-RAN
            git clone -q --branch dev_26_10 "$SRC" "$ctx"
        fi
        git -C "$ctx" cat-file -e 0fc9ea011d4897b22c6465678bd3b0c83fb29d39^{commit} ||
            { echo "$SRC does not contain commit 0fc9ea0 (branch dev_26_10)" >&2; exit 1; }
        cpu=$([ "$MARCH" = x86-64-v4 ] && echo avx512 || echo avx2)
        tag=localhost/tossi-ran:ubuntu-24.04-$cpu-0fc9ea0
        DOCKER_BUILDKIT=1 docker build -f images/tossi-ran/Dockerfile \
            --build-context ocudu-ran="$ctx" --build-arg MARCH="$MARCH" -t "$tag" .
        import "$tag"
        ;;
    srsue-zmq)
        tag=localhost/srsue-zmq:ubuntu-22.04-23.11
        docker build -f images/srsue-zmq/Dockerfile -t "$tag" .
        import "$tag"
        ;;
    oai-nrue-rfsim)
        tag=docker.io/adityagairola23/oai-nrue-rfsim:ubuntu-24.04-595e3af
        docker build -f images/oai-nrue-rfsim/Dockerfile -t "$tag" .
        import "$tag"
        ;;
    *) echo "unknown image $img" >&2; exit 2 ;;
    esac
    echo "built $tag"
done
