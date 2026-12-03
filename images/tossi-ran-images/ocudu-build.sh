#!/bin/sh
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
# ocudu-build.sh <DU_SPLIT_TYPE> "<targets>" [extra cmake args]: compile OCUDU-RAN (/src) with every radio the
# TOSSI-RAN images use, check what was built, and put the binaries in /opt/tossi-ran/bin.
# MARCH and NUM_JOBS come from the Dockerfile's build args.
set -eu
split=$1
targets=$2
shift 2

cmake -S /src -B /src/build \
    -DCMAKE_BUILD_TYPE=Release -DASSERT_LEVEL=MINIMAL -DBUILD_TESTING=False -DENABLE_WERROR=Off \
    -DMARCH="${MARCH}" -DDU_SPLIT_TYPE="${split}" \
    -DENABLE_RFSIM=On -DENABLE_ZEROMQ=On -DENABLE_UHD=On -DENABLE_DPDK=On \
    "$@"
make -C /src/build -j"${NUM_JOBS}" ${targets}

# a radio library CMake does not find is skipped silently: a binary without one fails only when that radio is used
for lib in rfsimulator zmq uhd; do
    test -f "/src/build/lib/radio/${lib}/libocudu_radio_${lib}.a" || { echo "radio driver ${lib} not built" >&2; exit 1; }
done

mkdir -p /opt/tossi-ran/bin
for t in ${targets}; do
    case $t in
    gnb) f=/src/build/apps/gnb/gnb ;;
    ocu) f=/src/build/apps/cu/ocu ;;
    odu) f=/src/build/apps/du/odu ;;
    odu_high) f=/src/build/apps/fapi_split/odu_high ;;
    odu_low_fapi) f=/src/build/apps/fapi_split/odu_low ;;   # the target's file is named odu_low
    ocudu-dappctl) f=/src/build/apps/tools/dappctl/ocudu-dappctl ;;                  # dApp builds (ENABLE_DAPP)
    ocudu-dapp-preflight) f=/src/build/apps/tools/dapp_preflight/ocudu-dapp-preflight ;;
    ocudu-dapp-package) f=/src/build/apps/tools/dapp_package/ocudu-dapp-package ;;
    *) echo "unknown target $t" >&2; exit 1 ;;
    esac
    cp "$f" /opt/tossi-ran/bin/
done
strip /opt/tossi-ran/bin/*

# every binary but the CU drives a radio, and the fronthaul and ACC100 need DPDK
for b in /opt/tossi-ran/bin/*; do
    case $b in */ocu | */ocudu-dapp*) continue ;; esac   # the CU and the dApp tools drive no radio
    nm -D "$b" 2>/dev/null | grep -q rte_eal_init || ldd "$b" | grep -q librte_eal ||
        { echo "$b is not linked with DPDK" >&2; exit 1; }
done

# a GPU binary needs the NVIDIA driver's libcuda.so.1, which only the host has: the CUDA image's stub stands in
stubs=""
if [ -e /usr/local/cuda/lib64/stubs/libcuda.so ]; then
    stubs=/tmp/cuda-stubs
    mkdir -p "$stubs"
    ln -sf /usr/local/cuda/lib64/stubs/libcuda.so "$stubs/libcuda.so.1"
fi
# the runtime images register DPDK's and UHD's libraries with ld.so; here the loader is told where they are
libs=$(ls -d /opt/dpdk/*/lib/x86_64-linux-gnu /opt/uhd/*/lib 2>/dev/null | tr '\n' ':')
ls -l /opt/tossi-ran/bin
for b in /opt/tossi-ran/bin/*; do
    case $b in */ocudu-dapp*) continue ;; esac            # the dApp tools have no --version
    LD_LIBRARY_PATH="${stubs:+$stubs:}${libs}" "$b" --version
done
rm -rf /tmp/cuda-stubs
