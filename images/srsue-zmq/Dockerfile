# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

# srsUE (srsRAN 4G) with the ZeroMQ radio: the simulated UE of the tossi-ran chart's
# radio.mode zmq, as in the OCUDU srsUE tutorial (docs.ocudu.org, tutorials/srsue).
#
# Ubuntu 22.04, the newest release srsRAN 4G 23.11 is supported and tested on. Build from the
# root of this project, on a host with internet access:
#   docker build -f images/srsue-zmq/Dockerfile -t localhost/srsue-zmq:ubuntu-22.04-23.11 .
#
# Build args
#   OS_VERSION       Ubuntu release for builder and runtime
#   SRSRAN_4G_REPO   Git repository
#   SRSRAN_4G_REF    Tag or commit to build
#   MARCH            gcc -march; x86-64-v3 = AVX2
#   NUM_JOBS         Parallel compile jobs, empty for all CPUs

ARG OS_VERSION=22.04

FROM ubuntu:${OS_VERSION} AS builder

ARG SRSRAN_4G_REPO=https://github.com/srsran/srsRAN_4G.git
ARG SRSRAN_4G_REF=release_23_11
ARG MARCH=x86-64-v3
ARG NUM_JOBS=""

RUN apt-get update && \
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      git ca-certificates build-essential cmake pkg-config \
      libfftw3-dev libmbedtls-dev libboost-program-options-dev libconfig++-dev libsctp-dev \
      libzmq3-dev && \
    rm -rf /var/lib/apt/lists/*

RUN git clone --depth 1 --branch "${SRSRAN_4G_REF}" "${SRSRAN_4G_REPO}" /src

# Only srsue: no eNB/EPC, no tests, no RF drivers but ZeroMQ.
RUN if [ -z "${NUM_JOBS}" ]; then NUM_JOBS=$(nproc); fi && \
    cmake -S /src -B /src/build -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_C_FLAGS="-march=${MARCH}" -DCMAKE_CXX_FLAGS="-march=${MARCH}" \
      -DENABLE_SRSENB=OFF -DENABLE_SRSEPC=OFF -DENABLE_SRSUE=ON \
      -DENABLE_UHD=OFF -DENABLE_BLADERF=OFF -DENABLE_SOAPYSDR=OFF -DENABLE_SKIQ=OFF \
      -DENABLE_ZEROMQ=ON -DENABLE_GUI=OFF -DBUILD_TESTING=OFF -DENABLE_WERROR=OFF && \
    cmake --build /src/build --target srsue -- -j"${NUM_JOBS}" && \
    strip /src/build/srsue/src/srsue && \
    { ls /src/build/lib/src/phy/rf/libsrsran_rf_zmq.so* >/dev/null || { echo "srsue built without ZeroMQ" >&2; exit 1; }; }

FROM ubuntu:${OS_VERSION} AS runtime

ARG SRSRAN_4G_REPO=https://github.com/srsran/srsRAN_4G.git
ARG SRSRAN_4G_REF=release_23_11

LABEL org.opencontainers.image.title="srsue-zmq" \
      org.opencontainers.image.description="srsUE (srsRAN 4G ${SRSRAN_4G_REF}) with the ZeroMQ radio" \
      org.opencontainers.image.source="${SRSRAN_4G_REPO}" \
      org.opencontainers.image.revision="${SRSRAN_4G_REF}" \
      org.opencontainers.image.licenses="AGPL-3.0-only"

# The radio libraries srsue loads at run time (libsrsran_rf*.so) sit next to it in the build.
RUN apt-get update && \
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      libfftw3-single3 libmbedcrypto7 libboost-program-options1.74.0 libconfig++9v5 libsctp1 \
      libzmq5 catatonit iproute2 iputils-ping iperf3 procps && \
    rm -rf /var/lib/apt/lists/*

COPY --from=builder /src/build/srsue/src/srsue /usr/local/bin/srsue
COPY --from=builder /src/build/lib/src/phy/rf/libsrsran_rf*.so* /usr/local/lib/
COPY --from=builder /src/LICENSE /licenses/LICENSE
RUN ldconfig && \
    for f in /usr/local/bin/srsue /usr/local/lib/libsrsran_rf*.so*; do \
      if ldd "$f" | grep "not found"; then echo "$f: missing library" >&2; exit 1; fi; \
    done
