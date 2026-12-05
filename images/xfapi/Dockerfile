# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

# xFAPI (coRAN Labs, https://github.com/coranlabs/xFAPI): the bridge between an L1 and an L2 of the FAPI split.
# Here in OCUDU_OCUDU mode: OCUDU odu_low (tossi-ran-*-l1-fapi) <-> xFAPI <-> OCUDU odu_high (tossi-ran-*-du-fapi), the
# three DPDK processes sharing one xSM memzone (xsm_bridge) under one --file-prefix.
#
# DPDK multi-process needs the same DPDK build in every process: DPDK 25.11.2 built as OCUDU's
# docker/scripts/build_dpdk.sh builds it for the TOSSI images (prefix /opt/dpdk/25.11.2, -Dcpu_instruction_set
# x86-64-v4), so the node needs AVX-512 like the other TOSSI RAN images.
#
# Build from the root of this project:
#   docker build -f images/xfapi/Dockerfile -t docker.io/tossifoundation/xfapi:2.3.0-98a7e7a .
#
# Not here: the Aerial modes need nvIPC sources packed from a running NVIDIA Aerial container (NVIDIA licence), and
# the OAI modes need OAI's nFAPI sources synced in (sync_nfapi.sh) from the OAI L1 they talk to.

ARG OS_VERSION=24.04

FROM ubuntu:${OS_VERSION} AS build
ARG DPDK_VERSION=25.11.2
ARG MARCH=x86-64-v4
ARG XFAPI_REPO=https://github.com/coranlabs/xFAPI.git
ARG XFAPI_REF=98a7e7a99d1162680d65e93c7aa77c84a22f487f
ENV DEBIAN_FRONTEND=noninteractive TZ=Etc/UTC
RUN apt-get update && apt-get install -y --no-install-recommends \
      ca-certificates curl xz-utils git build-essential cmake pkg-config ninja-build meson python3-pyelftools \
      libnuma-dev libfdt-dev libyaml-dev zlib1g-dev libhugetlbfs-dev && \
    rm -rf /var/lib/apt/lists/*
# DPDK as OCUDU's build_dpdk.sh builds it (the same version, prefix and CPU level as odu_low / odu_high)
RUN cd /tmp && curl -fsSL "https://fast.dpdk.org/rel/dpdk-${DPDK_VERSION}.tar.xz" | tar xJf - && \
    cd dpdk*"${DPDK_VERSION}" && \
    meson setup build --prefix "/opt/dpdk/${DPDK_VERSION}" -Dcpu_instruction_set=${MARCH} && \
    meson compile -C build && meson install -C build && \
    rm -rf /tmp/dpdk* /opt/dpdk/${DPDK_VERSION}/bin/*
# xFAPI's CMake links DPDK by name (-lrte_*) without pkg-config's library dir: the linker and ldd need it given
ENV PKG_CONFIG_PATH=/opt/dpdk/${DPDK_VERSION}/lib/x86_64-linux-gnu/pkgconfig DPDK_PATH=/opt/dpdk/${DPDK_VERSION} \
    LIBRARY_PATH=/opt/dpdk/${DPDK_VERSION}/lib/x86_64-linux-gnu LD_LIBRARY_PATH=/opt/dpdk/${DPDK_VERSION}/lib/x86_64-linux-gnu
RUN git clone "${XFAPI_REPO}" /xfapi && git -C /xfapi checkout --detach "${XFAPI_REF}"
WORKDIR /xfapi
RUN ./build_xfapi.sh --mode=ocudu_ocudu && mv bin/xfapi_main bin/xfapi_ocudu_ocudu && \
    ldd bin/xfapi_ocudu_ocudu | grep -E "librte_eal" | grep -q "/opt/dpdk/${DPDK_VERSION}" || \
      { echo "xfapi_main not linked to DPDK ${DPDK_VERSION}" >&2; ldd bin/xfapi_ocudu_ocudu >&2; exit 1; }

FROM ubuntu:${OS_VERSION} AS runtime
ARG DPDK_VERSION=25.11.2
ARG XFAPI_REF=98a7e7a99d1162680d65e93c7aa77c84a22f487f
LABEL org.opencontainers.image.title="xfapi" \
      org.opencontainers.image.description="coRAN Labs xFAPI, OCUDU_OCUDU mode (FAPI split bridge between OCUDU odu_low and odu_high), DPDK 25.11" \
      org.opencontainers.image.source="https://github.com/coranlabs/xFAPI" \
      org.opencontainers.image.revision="${XFAPI_REF}" \
      org.opencontainers.image.licenses="Apache-2.0"
ENV DEBIAN_FRONTEND=noninteractive TZ=Etc/UTC
RUN apt-get update && apt-get install -y --no-install-recommends \
      libnuma1 libfdt1 libatomic1 libyaml-0-2 zlib1g libhugetlbfs0 catatonit iproute2 && \
    rm -rf /var/lib/apt/lists/*
COPY --from=build /opt/dpdk /opt/dpdk
COPY --from=build /xfapi/src/ipc/xsm/libxsm.so /usr/local/lib/libxsm.so
COPY --from=build /xfapi/bin/ /usr/local/bin/
COPY --from=build /xfapi/conf /etc/xfapi
RUN echo "/opt/dpdk/${DPDK_VERSION}/lib/x86_64-linux-gnu" > /etc/ld.so.conf.d/dpdk.conf && ldconfig && \
    ! ldd /usr/local/bin/xfapi_ocudu_ocudu | grep "not found" && mkdir -p /xfapi/generated_logs
# xFAPI writes generated_logs/ and message_stats.json under its working directory
WORKDIR /xfapi
ENTRYPOINT ["/usr/bin/catatonit", "--"]
CMD ["xfapi_ocudu_ocudu", "--cfgfile", "/etc/xfapi/ocudu_ocudu_config.yaml"]
