# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

# The arm64 images of the Aerial FAPI split on an NVIDIA DGX Spark (GB10): Aerial L1 <-nvIPC-> xFAPI <-xSM-> odu_high.
#   --target du-fapi       tossi-ran-commercial-du-fapi: TOSSI L2 (odu_high)
#   --target xfapi-aerial  xfapi in AERIAL_OCUDU mode
#   --target cu            tossi-ran-cu: TOSSI CU (ocu), from the du-fapi build tree
# Both from the same DPDK and libxsm.so stage: the two are DPDK primary/secondary on one xSM memzone, which needs the
# same DPDK build in both processes.
#
# du-fapi: OCUDU-RAN dev built as the tossi.org guide builds it
# (ran-integration/fapi-split/aerial-xfapi-ocudu): split 7.2, DPDK on, UHD off, ASSERT_LEVEL MINIMAL, -march=armv8-a.
# Same layout, user, entrypoint and config path as the amd64 image, so charts/tossi-ran-du runs it unchanged.
#
# libxsm.so: OCUDU-RAN ships it prebuilt for x86-64 only. It is built here from the xSM sources (../xsm, same API as
# OCUDU-RAN's include/ocudu/xsm/xsm/xsm.h) and replaces the prebuilt one before OCUDU links against it.
# DPDK 25.11.2 as in the amd64 images.
#
# xfapi-aerial: coRAN Labs xFAPI (XFAPI_REF, as images/xfapi) with --mode=aerial_ocudu. nvIPC is built from the Aerial
# tree the L1 runs (build context `aerial`, NVIDIA aerial-cuda-accelerated-ran, Apache-2.0) with its own pack_nvipc.sh,
# so it matches cuphycontroller's; the nFAPI codec sources come from build context `nfapi` (xFAPI's src/ipc/nfapi as
# its sync_nfapi.sh writes it from an OAI tree).
#
# Build on an arm64 host, from images/:
#   git -C <OCUDU-RAN> archive --prefix=ocudu-ran/ <ref> | tar -x -C /tmp
#   docker build -f tossi-ran-arm64/Dockerfile --target du-fapi --build-context ocudu-ran=/tmp/ocudu-ran \
#     --build-arg OCUDU_RAN_REF=<ref> -t docker.io/tossifoundation/tossi-ran-commercial-du-fapi:<ref7>-arm64 .
#   docker build -f tossi-ran-arm64/Dockerfile --target xfapi-aerial --build-context ocudu-ran=/tmp/ocudu-ran \
#     --build-context aerial=<aerial-cuda-accelerated-ran 26-1> --build-context nfapi=<xFAPI src/ipc/nfapi> \
#     -t docker.io/tossifoundation/xfapi:2.3.0-98a7e7a-aerial-arm64 .
#   docker build -f tossi-ran-arm64/Dockerfile --target cu --build-context ocudu-ran=/tmp/ocudu-ran \
#     --build-arg OCUDU_RAN_REF=<ref> -t docker.io/tossifoundation/tossi-ran-cu:<ref7>-arm64 .

ARG OS_VERSION=24.04

FROM ubuntu:${OS_VERSION} AS base
ARG DPDK_VERSION=25.11.2
ARG MARCH=armv8-a
ENV DEBIAN_FRONTEND=noninteractive
COPY --from=ocudu-ran docker/scripts/ /opt/ocudu-scripts/
RUN /opt/ocudu-scripts/install_dependencies.sh build && /opt/ocudu-scripts/install_dpdk_dependencies.sh build && \
    apt-get update && apt-get install -y --no-install-recommends ca-certificates curl xz-utils pkg-config libhugetlbfs-dev libzmq3-dev && \
    rm -rf /var/lib/apt/lists/*
# DPDK: -Dplatform=generic is DPDK's portable arm64 build (armv8-a baseline), the arm counterpart of x86-64-v4
RUN cd /tmp && curl -fsSL "https://fast.dpdk.org/rel/dpdk-${DPDK_VERSION}.tar.xz" | tar xJf - && cd dpdk*"${DPDK_VERSION}" && \
    meson setup build --prefix "/opt/dpdk/${DPDK_VERSION}" -Dplatform=generic && \
    meson compile -C build && meson install -C build && \
    rm -rf /tmp/dpdk* "/opt/dpdk/${DPDK_VERSION}/bin/"*
ENV DPDK_DIR=/opt/dpdk/${DPDK_VERSION} \
    PKG_CONFIG_PATH=/opt/dpdk/${DPDK_VERSION}/lib/aarch64-linux-gnu/pkgconfig \
    LD_LIBRARY_PATH=/opt/dpdk/${DPDK_VERSION}/lib/aarch64-linux-gnu
# libxsm.so from source (the sources include "wls_mod/core/...": wls_mod is the source root)
COPY xsm/ /xsm/
RUN cd /xsm && ln -s . wls_mod && \
    gcc -shared -fPIC -O2 -Wall -Wno-deprecated-declarations -march=${MARCH} -I. -Iwls $(pkg-config --cflags libdpdk) \
      core/sm_queue.c core/sm_spsc_ring.c core/sm_wakeup.c wls/wls_lib_dpdk.c xsm/xsm_lib.c xsm/xsm_dpdk_eth.c \
      -Wl,-soname,libxsm.so -o libxsm.so $(pkg-config --libs libdpdk) -lhugetlbfs -lpthread && \
    nm -D --defined-only libxsm.so | grep -q " XSM_Open$"

FROM base AS build
ARG DPDK_VERSION=25.11.2
ARG MARCH=armv8-a
COPY --from=ocudu-ran / /src/
RUN cp /xsm/libxsm.so /src/include/ocudu/xsm/libxsm.so && mkdir /src/build && cd /src/build && \
    cmake -DDU_SPLIT_TYPE=SPLIT_7_2 -DENABLE_DPDK=ON -DENABLE_UHD=OFF -DASSERT_LEVEL=MINIMAL -DMARCH=${MARCH} ../ && \
    make -j"$(nproc)" odu_high && \
    ldd apps/du/odu_high | grep -q "libxsm.so => /src/include/ocudu/xsm/libxsm.so" && \
    ldd apps/du/odu_high | grep -q "librte_eal.so.* => /opt/dpdk/${DPDK_VERSION}/"

# the run-time of both OCUDU images (odu_high, ocu)
FROM ubuntu:${OS_VERSION} AS runtime
ARG DPDK_VERSION=25.11.2
ENV DEBIAN_FRONTEND=noninteractive
COPY --from=build /opt/ocudu-scripts/ /usr/local/etc/ocudu-scripts/
RUN /usr/local/etc/ocudu-scripts/install_dependencies.sh run && /usr/local/etc/ocudu-scripts/install_dpdk_dependencies.sh run && \
    apt-get update && apt-get install -y --no-install-recommends \
      libhugetlbfs0 libzmq5 catatonit procps libcap2-bin iproute2 ethtool && \
    rm -rf /var/lib/apt/lists/*
COPY --from=build /opt/dpdk /opt/dpdk
COPY --from=build /src/configs/ /etc/tossi-ran/configs/
COPY --from=build /src/LICENSE /licenses/LICENSE
COPY tossi-ran-images/tossi-ran-finish /usr/local/sbin/
# file capabilities put ld.so in secure mode, which ignores LD_LIBRARY_PATH: register the libraries instead
RUN echo "/opt/dpdk/${DPDK_VERSION}/lib/aarch64-linux-gnu" > /etc/ld.so.conf.d/tossi-ran.conf

# tossi-ran-cu for arm64: ocu from the same build tree (the CU of the Aerial stack on a DGX Spark)
FROM build AS cu-build
RUN cd /src/build && make -j"$(nproc)" ocu

FROM runtime AS cu
ARG MARCH=armv8-a
ARG OCUDU_RAN_REF=""
COPY --from=cu-build /src/build/apps/cu/ocu /usr/local/bin/ocu
RUN tossi-ran-finish ocu cu.yml
LABEL org.opencontainers.image.title="tossi-ran-cu" \
      org.opencontainers.image.description="TOSSI CU (ocu), arm64" \
      org.opencontainers.image.source="https://github.com/TOSSI-Foundation/OCUDU-RAN" \
      org.opencontainers.image.revision="${OCUDU_RAN_REF}" \
      org.opencontainers.image.licenses="BSD-3-Clause-Open-MPI" \
      tossi.ran.march="${MARCH}"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/ocu"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime AS du-fapi
ARG MARCH=armv8-a
ARG OCUDU_RAN_REF=""
COPY --from=base /xsm/libxsm.so /usr/local/lib/libxsm.so
COPY --from=build /src/build/apps/du/odu_high /usr/local/bin/odu_high
RUN tossi-ran-finish odu_high aerial_l1_xfapi_ocudu_l2.yaml
LABEL org.opencontainers.image.title="tossi-ran-commercial-du-fapi" \
      org.opencontainers.image.description="TOSSI L2 (odu_high) for the Aerial FAPI split, arm64" \
      org.opencontainers.image.source="https://github.com/TOSSI-Foundation/OCUDU-RAN" \
      org.opencontainers.image.ref.name="dev" \
      org.opencontainers.image.revision="${OCUDU_RAN_REF}" \
      org.opencontainers.image.licenses="BSD-3-Clause-Open-MPI" \
      tossi.ran.march="${MARCH}"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu_high"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM base AS xfapi-build
ARG DPDK_VERSION=25.11.2
ARG XFAPI_REPO=https://github.com/coranlabs/xFAPI.git
ARG XFAPI_REF=98a7e7a99d1162680d65e93c7aa77c84a22f487f
RUN apt-get update && apt-get install -y --no-install-recommends git libyaml-dev zlib1g-dev libsctp-dev libpcap-dev && \
    rm -rf /var/lib/apt/lists/*
RUN git clone "${XFAPI_REPO}" /xfapi && git -C /xfapi checkout --detach "${XFAPI_REF}"
# nvIPC: Aerial's pack_nvipc.sh (what xFAPI's guide runs inside the Aerial container), straight into xFAPI's tree
COPY --from=aerial cuPHY-CP/gt_common_libs/ /aerial/cuPHY-CP/gt_common_libs/
COPY --from=aerial cuPHY-CP/container/patches/ /aerial/cuPHY-CP/container/patches/
COPY --from=aerial cuPHY/nvlog/ /aerial/cuPHY/nvlog/
RUN cd /aerial/cuPHY-CP/gt_common_libs && cuBB_SDK=/aerial TEMP_SRC_DIR=/xfapi/src/ipc/nvipc ./pack_nvipc.sh >/dev/null && \
    cd /xfapi/src/ipc/nvipc && cmake . && make -j"$(nproc)" && test -f nvIPC/libnvipc.so
COPY --from=nfapi / /xfapi/src/ipc/nfapi/
# xFAPI's src/ipc/xsm/libxsm.so is x86-64 only: the arm64 one from base. Its CMake names DPDK's x86 pkgconfig dir
# (PKG_CONFIG_PATH from base gives the arm64 one first) and links DPDK by name (-lrte_*): LIBRARY_PATH gives the dir.
RUN cp /xsm/libxsm.so /xfapi/src/ipc/xsm/libxsm.so && cd /xfapi && \
    DPDK_PATH="${DPDK_DIR}" LIBRARY_PATH="${DPDK_DIR}/lib/aarch64-linux-gnu" ./build_xfapi.sh --mode=aerial_ocudu && \
    mv bin/xfapi_main bin/xfapi_aerial_ocudu && mkdir -p /out/lib && \
    find build src/ipc/nvipc -name "lib*.so*" ! -path "*/CMakeFiles/*" -exec cp -a {} /out/lib/ \;

FROM ubuntu:${OS_VERSION} AS xfapi-aerial
ARG DPDK_VERSION=25.11.2
ARG XFAPI_REF=98a7e7a99d1162680d65e93c7aa77c84a22f487f
LABEL org.opencontainers.image.title="xfapi" \
      org.opencontainers.image.description="coRAN Labs xFAPI, AERIAL_OCUDU mode (NVIDIA Aerial L1 over nvIPC <-> OCUDU odu_high over xSM), arm64, DPDK 25.11" \
      org.opencontainers.image.source="https://github.com/coranlabs/xFAPI" \
      org.opencontainers.image.revision="${XFAPI_REF}" \
      org.opencontainers.image.licenses="Apache-2.0"
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
      libnuma1 libfdt1 libatomic1 libyaml-0-2 zlib1g libhugetlbfs0 libsctp1 libpcap0.8t64 libbsd0 libstdc++6 catatonit iproute2 && \
    rm -rf /var/lib/apt/lists/*
COPY --from=base /opt/dpdk /opt/dpdk
COPY --from=base /xsm/libxsm.so /usr/local/lib/libxsm.so
COPY --from=xfapi-build /out/lib/ /usr/local/lib/xfapi/
COPY --from=xfapi-build /xfapi/bin/ /usr/local/bin/
COPY --from=xfapi-build /xfapi/conf /etc/xfapi
RUN printf '%s\n' "/opt/dpdk/${DPDK_VERSION}/lib/aarch64-linux-gnu" /usr/local/lib/xfapi > /etc/ld.so.conf.d/xfapi.conf && ldconfig && \
    ! ldd /usr/local/bin/xfapi_aerial_ocudu | grep "not found" && mkdir -p /xfapi/generated_logs
# xFAPI writes generated_logs/ and message_stats.json under its working directory
WORKDIR /xfapi
ENTRYPOINT ["/usr/bin/catatonit", "--"]
CMD ["xfapi_aerial_ocudu", "--cfgfile", "/etc/xfapi/aerial_ocudu_config.yaml"]
