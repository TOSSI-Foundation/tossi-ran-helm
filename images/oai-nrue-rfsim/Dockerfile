# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

# OAI nrUE (nr-uesoftmodem) with the rfsimulator radio, built from TOSSI OAI-RAN
# (branch rfsim_ocudu), for the oai-nrue-rfsim chart.
#
# Builds the same way as the TOSSI rfsim testbed docs (build_oai -I, then
# build_oai --nrUE -w SIMU) and installs the runtime the way OAI's own
# docker/Dockerfile.nrUE.ubuntu does, minus the USRP/BladeRF drivers. Adds iperf3 and ping
# so the end-to-end checks run from inside each UE pod.
#
# Build from the root of this project:
#   docker build -f images/oai-nrue-rfsim/Dockerfile \
#     -t docker.io/tossifoundation/oai-nrue-rfsim:ubuntu-24.04-595e3af .
#
# Build args
#   OS_VERSION       Ubuntu release for builder and runtime (OAI's images use noble)
#   OAI_RAN_REPO     Git repository to build
#   OAI_RAN_REF      Commit to build (the one validated end to end bare-metal)
#   BUILD_OPTIONS    Extra build_oai flags; --noavx512 keeps the image runnable on AVX2 hosts

ARG OS_VERSION=24.04

FROM ubuntu:${OS_VERSION} AS builder

ARG OAI_RAN_REPO=https://github.com/TOSSI-Foundation/OAI-RAN.git
ARG OAI_RAN_REF=595e3af97e7fd41a1d21ab7a32512461cbc6cda6
ARG BUILD_OPTIONS="--noavx512"

ENV DEBIAN_FRONTEND=noninteractive TZ=Etc/UTC

RUN apt-get update && \
    apt-get install -y --no-install-recommends git ca-certificates build-essential && \
    rm -rf /var/lib/apt/lists/*

RUN git clone --branch rfsim_ocudu "${OAI_RAN_REPO}" /oai-ran && \
    git -C /oai-ran checkout --detach "${OAI_RAN_REF}"

WORKDIR /oai-ran/cmake_targets
RUN apt-get update && \
    ./build_oai -I && \
    ./build_oai --nrUE -w SIMU --ninja ${BUILD_OPTIONS} && \
    rm -rf /var/lib/apt/lists/*

FROM ubuntu:${OS_VERSION} AS runtime

ARG OAI_RAN_REF=595e3af97e7fd41a1d21ab7a32512461cbc6cda6

LABEL org.opencontainers.image.title="oai-nrue-rfsim" \
      org.opencontainers.image.description="OAI nr-uesoftmodem with the rfsimulator radio (TOSSI OAI-RAN, branch rfsim_ocudu)" \
      org.opencontainers.image.source="https://github.com/TOSSI-Foundation/OAI-RAN/tree/rfsim_ocudu" \
      org.opencontainers.image.revision="${OAI_RAN_REF}" \
      org.opencontainers.image.licenses="OAI-PL-1.1"

ENV DEBIAN_FRONTEND=noninteractive TZ=Etc/UTC
ENV PATH="/opt/oai-nr-ue/bin:${PATH}"

# nr-uesoftmodem and the libraries it loads link only against libconfig, libcrypto and
# libyaml-cpp beyond libc/libstdc++ (checked with ldd on the bare-metal build). Plus
# catatonit (PID 1) and the tools the end-to-end checks use.
RUN apt-get update && \
    apt-get install -y --no-install-recommends \
      libconfig9 libssl3t64 libyaml-cpp0.8 \
      tzdata procps iproute2 iputils-ping iperf3 catatonit && \
    rm -rf /var/lib/apt/lists/*

WORKDIR /opt/oai-nr-ue/bin
COPY --from=builder /oai-ran/cmake_targets/ran_build/build/nr-uesoftmodem ./

# nr-uesoftmodem dlopen()s its radio, coding and config libraries by name, so ship all of
# them (rfsimulator, coding, ldpc, dfts, params_*, ...).
COPY --from=builder /oai-ran/cmake_targets/ran_build/build/*.so /usr/local/lib/

WORKDIR /opt/oai-nr-ue/etc
COPY --from=builder /oai-ran/targets/PROJECTS/GENERIC-NR-5GC/CONF/uecap_ports1.xml ./
COPY --from=builder /oai-ran/LICENSE /licenses/LICENSE

# Fail the build here, not at pod start, if a shared library is missing.
RUN ldconfig && \
    ! ldd /opt/oai-nr-ue/bin/nr-uesoftmodem /usr/local/lib/*.so | grep "not found"

WORKDIR /opt/oai-nr-ue
ENTRYPOINT ["/usr/bin/catatonit", "--"]
CMD ["nr-uesoftmodem", "--help"]
