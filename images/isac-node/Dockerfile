# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

# coRAN Labs ISAC node: OAI nr-uesoftmodem with the CSI-RS sensing tap (coranlabs/ISAC_node_nrUE), on a USRP
# (X410 in the reference testbed), plus the receiver tools (tools/isac: CSI monitor, range-Doppler, selftest).
# The UE attaches to an OCUDU gNB (the LiteON O-RU, split 7.2x), takes the downlink CSI-RS/TRS channel estimates it
# computes anyway and streams them over UDP (--isac-udp, port 5556) to the receiver. See tools/isac/TECHNICAL.md
# in that repo, and https://coranlabs.com/isac.
#
# Built from the GitHub repo, not a local tree. From the root of this project:
#   docker build -f images/isac-node/Dockerfile -t localhost:5050/coranlabs/isac-node:<ref> .
#   docker push localhost:5050/coranlabs/isac-node:<ref>      # the local registry (images/isac-node/README.md)
#
# Build args
#   OS_VERSION     Ubuntu release for builder and runtime
#   ISAC_REPO      Git repository to build
#   ISAC_REF       Branch or commit to build (default: main, read with git pull at build time)
#   UHD_VERSION    UHD built from source with OAI's TDD patch. 4.7.0.0 is what the reference testbed's X410 runs with:
#                  the USRP's FPGA/filesystem must be compatible with the host-side UHD
#   BUILD_OPTIONS  Extra build_oai flags. Empty builds for the build machine's CPU (AVX-512 here, which a 100 MHz
#                  2-RX UE wants); --noavx512 for AVX2-only hosts
#   OAI_MARCH      With --noavx512 OAI still compiles for -march=native (the build machine's CPU, minus AVX-512);
#                  "x86-64-v3 -mpclmul" makes the image run on any AVX2 CPU instead (the -avx2 images; OAI
#                  compiles PCLMUL code, which x86-64-v3 leaves out). Empty: OAI's own choice

ARG OS_VERSION=24.04

FROM ubuntu:${OS_VERSION} AS builder

ARG ISAC_REPO=https://github.com/coranlabs/ISAC_node_nrUE.git
ARG ISAC_REF=main
ARG UHD_VERSION=4.7.0.0

ENV DEBIAN_FRONTEND=noninteractive TZ=Etc/UTC BUILD_UHD_FROM_SOURCE=True UHD_VERSION=${UHD_VERSION}

RUN apt-get update && \
    apt-get install -y --no-install-recommends git ca-certificates build-essential && \
    rm -rf /var/lib/apt/lists/*

RUN for i in 1 2 3; do rm -rf /isac; git clone "${ISAC_REPO}" /isac && break; echo "clone: try $i failed, again"; sleep 10; done && \
    git -C /isac checkout "${ISAC_REF}" && \
    git -C /isac rev-parse HEAD > /isac/REVISION

WORKDIR /isac/cmake_targets
# dependencies and UHD from source (a layer of its own: the slow part, cached across UE rebuilds); -I with -w USRP
# also configures ran_build with Makefiles, so the UE build below stays on make (no --ninja)
# (retried: UHD and the other sources come by git clone, which a slow line can cut off half way)
RUN apt-get update && \
    for i in 1 2 3; do ./build_oai -I -w USRP && ok=1 && break; echo "dependencies: try $i failed, again"; sleep 10; done && \
    [ -n "$ok" ] && rm -rf /var/lib/apt/lists/*
# the compile options come after the dependencies' layer, so changing them never downloads UHD again
ARG BUILD_OPTIONS=""
ARG OAI_MARCH=""
RUN if [ -n "${OAI_MARCH}" ]; then sed -i "s/-march=native/-march=${OAI_MARCH}/g" /isac/CMakeLists.txt && \
      grep -c "march=${OAI_MARCH}" /isac/CMakeLists.txt; fi && \
    { ./build_oai --nrUE -w USRP ${BUILD_OPTIONS} || { grep -hE "error|Error" log/*.txt | grep -v "Werror" | head -40; exit 1; }; }

# every shared library the UE, its plug-ins and UHD load, outside glibc and the C++ runtime (the runtime image has
# those): copied as found, so no package names to guess
RUN mkdir /deps && \
    ldd ran_build/build/nr-uesoftmodem ran_build/build/*.so /usr/local/lib/libuhd.so.* /usr/local/bin/uhd_find_devices /usr/local/bin/uhd_usrp_probe | awk '/=> \//{print $3}' | sort -u | \
      grep -vE '/(libc|libm|libdl|librt|libpthread|libgcc_s|libstdc\+\+|ld-linux[^/]*)\.so' | \
      xargs -I{} cp -L {} /deps/

FROM ubuntu:${OS_VERSION} AS runtime

ARG ISAC_REF=main
ARG UHD_VERSION=4.7.0.0

LABEL org.opencontainers.image.title="isac-node" \
      org.opencontainers.image.vendor="coRAN Labs" \
      org.opencontainers.image.description="coRAN Labs ISAC node: OAI nr-uesoftmodem with the CSI-RS sensing tap, USRP (UHD ${UHD_VERSION}), and the ISAC receiver tools" \
      org.opencontainers.image.source="https://github.com/coranlabs/ISAC_node_nrUE" \
      org.opencontainers.image.url="https://coranlabs.com/isac" \
      org.opencontainers.image.licenses="OAI-PL-1.1"

ENV DEBIAN_FRONTEND=noninteractive TZ=Etc/UTC
ENV PATH="/opt/oai-nr-ue/bin:/opt/isac/tools:${PATH}"

# The receiver tools' Python + numpy (headless; no matplotlib in the image) and what the pod's checks use. The UE's
# own libraries come from the builder (/deps); the build fails below if one is missing.
RUN apt-get update && \
    apt-get install -y --no-install-recommends \
      python3 python3-numpy \
      tzdata procps iproute2 iputils-ping iperf3 ethtool catatonit && \
    rm -rf /var/lib/apt/lists/*

WORKDIR /opt/oai-nr-ue/bin
COPY --from=builder /isac/cmake_targets/ran_build/build/nr-uesoftmodem ./
# nr-uesoftmodem dlopen()s its radio (liboai_usrpdevif), coding and config libraries by name: ship all of them
COPY --from=builder /isac/cmake_targets/ran_build/build/*.so /usr/local/lib/
COPY --from=builder /deps/ /usr/local/lib/
COPY --from=builder /usr/local/bin/uhd_find_devices /usr/local/bin/uhd_usrp_probe /usr/local/bin/
# UHD's RFNoC block definitions (an X4xx needs them); not the FPGA image bundle build_oai downloads (690 MB): the
# X410 boots its FPGA from its own filesystem. uhd_images_downloader fetches them if a USRP ever needs one.
COPY --from=builder /usr/local/share/uhd/rfnoc /usr/local/share/uhd/rfnoc

COPY --from=builder /isac/tools/isac /opt/isac/tools
COPY --from=builder /isac/targets/PROJECTS/GENERIC-NR-5GC/CONF/uecap_ports1.xml /opt/oai-nr-ue/etc/
COPY --from=builder /isac/REVISION /opt/isac/REVISION
COPY --from=builder /isac/LICENSE /licenses/LICENSE

# Fail the build here, not at pod start, if a shared library is missing.
RUN ldconfig && \
    ! ldd /opt/oai-nr-ue/bin/nr-uesoftmodem /usr/local/lib/*.so /usr/local/bin/uhd_* | grep "not found" && \
    python3 /opt/isac/tools/isac_selftest.py

WORKDIR /opt/oai-nr-ue
ENTRYPOINT ["/usr/bin/catatonit", "--"]
CMD ["nr-uesoftmodem", "--help"]
