#!/bin/sh
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
# runtime-setup.sh: the packages and library paths every TOSSI-RAN image runs with (the helm handover's runtime
# stage): OCUDU's and DPDK's run-time dependencies, UHD's libraries, catatonit as PID 1, the USRP B2xx FPGA images.
set -eu
/usr/local/etc/ocudu-scripts/install_dependencies.sh run
/usr/local/etc/ocudu-scripts/install_dpdk_dependencies.sh run
apt-get update
DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    libboost-chrono1.83.0t64 libboost-filesystem1.83.0 libboost-program-options1.83.0 \
    libboost-serialization1.83.0 libboost-thread1.83.0 libusb-1.0-0 python3 python3-requests \
    libzmq5 libhugetlbfs0 catatonit curl procps libcap2-bin iproute2 ethtool
rm -rf /var/lib/apt/lists/*
# file capabilities put ld.so in secure mode, which ignores LD_LIBRARY_PATH: register the libraries instead
for d in /opt/uhd/* /opt/dpdk/*; do
    printf '%s\n' "$d/lib" "$d/lib64" "$d/lib/x86_64-linux-gnu"
done > /etc/ld.so.conf.d/tossi-ran.conf
ldconfig
mkdir -p "${UHD_IMAGES_DIR}"
uhd_images_downloader -t b2xx -i "${UHD_IMAGES_DIR}"
