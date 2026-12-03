# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

# syntax=docker/dockerfile:1
# TOSSI-RAN images: the shared stages. build.py appends one final stage per image of the TOSSI-RAN image sheet
# (named exactly as in the sheet) and builds them. Six compile runs make every binary the 28 images need:
#   build-cpu       DU_SPLIT_TYPE=DYNAMIC     gnb ocu odu       rfsim, ZeroMQ, UHD, DPDK (ACC100 through bbdev)
#   build-cpu-fapi  DU_SPLIT_TYPE=SPLIT_FAPI  odu_high odu_low  the same radios, L2 and L1 over the FAPI split (xSM)
#   build-gpu-prach       build-cpu + GPU PRACH detection (ENABLE_DFT_GPU)
#   build-gpu-fh          build-cpu + GPU uplink inline fronthaul (ENABLE_GPU_FRONTHAUL; O-RAN split 7.2 only)
#   build-gpu-fapi-prach  build-cpu-fapi + GPU PRACH detection
#   build-gpu-fapi-fh     build-cpu-fapi + GPU uplink inline fronthaul
# Adapted from the TOSSI RAN helm handover (images/tossi-ran/Dockerfile): UHD and DPDK built from source as
# upstream OCUDU does, file capabilities, catatonit as PID 1.
#
# Build contexts: this folder (the default) and ocudu-ran = the OCUDU-RAN git repository. Only the committed
# OCUDU_RAN_REF is built, never uncommitted changes in that repository.

ARG OS_VERSION=24.04
ARG CUDA_VERSION=13.2.1
ARG UHD_VERSION=4.9.0.1
ARG DPDK_VERSION=25.11.2
ARG MARCH=x86-64-v4
ARG CUDA_ARCHS="80;86;89;90"
ARG NUM_JOBS=20
ARG OCUDU_RAN_BRANCH=dev_26_10
ARG OCUDU_RAN_REF=ba333fef1618912fc11227fcecb3dc1ca3082aa0
ARG MATHDX=nvidia-mathdx-26.03.0-cuda13
# the dApp images (build.py: the TOSSI-RAN dApp branch, the OCUDU dApp SDK, FlatBuffers for Class C)
ARG OCUDU_RAN_DAPP_BRANCH=dapp_class_bc
ARG OCUDU_RAN_DAPP_REF=910c70d42d
ARG DAPP_SDK_REF=b5d2eb5
ARG FLATBUFFERS_VERSION=23.5.26

# ---- the source, at the pinned commit
FROM ubuntu:${OS_VERSION} AS source
RUN apt-get update && \
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends git ca-certificates && \
    rm -rf /var/lib/apt/lists/*
ARG OCUDU_RAN_BRANCH
ARG OCUDU_RAN_REF
# the context's files belong to the build host's user: git refuses them as "dubious ownership" without safe.directory
RUN --mount=type=bind,from=ocudu-ran,target=/mnt/ocudu-ran \
    git config --global --add safe.directory '*' && \
    git clone -q --no-local --branch "${OCUDU_RAN_BRANCH}" /mnt/ocudu-ran /src && \
    git -C /src checkout -q --detach "${OCUDU_RAN_REF}"

# ---- build dependencies: plain Ubuntu, and the same on NVIDIA's CUDA image for the GPU builds
FROM ubuntu:${OS_VERSION} AS deps
COPY --from=source /src/docker/scripts/ /opt/ocudu-scripts/
RUN /opt/ocudu-scripts/install_dependencies.sh build && \
    /opt/ocudu-scripts/install_docker_dependencies.sh build && \
    /opt/ocudu-scripts/install_uhd_dependencies.sh build && \
    /opt/ocudu-scripts/install_dpdk_dependencies.sh build && \
    apt-get update && \
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends libzmq3-dev && \
    rm -rf /var/lib/apt/lists/*

FROM nvidia/cuda:${CUDA_VERSION}-devel-ubuntu${OS_VERSION} AS deps-gpu
COPY --from=source /src/docker/scripts/ /opt/ocudu-scripts/
RUN /opt/ocudu-scripts/install_dependencies.sh build && \
    /opt/ocudu-scripts/install_docker_dependencies.sh build && \
    /opt/ocudu-scripts/install_uhd_dependencies.sh build && \
    /opt/ocudu-scripts/install_dpdk_dependencies.sh build && \
    apt-get update && \
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends libzmq3-dev && \
    rm -rf /var/lib/apt/lists/*
# NVIDIA MathDx (cuFFTDx) for the GPU PRACH detector: used at compile time only, not shipped in any image
ARG MATHDX
COPY third_party/${MATHDX}/ /opt/${MATHDX}/

# ---- UHD (USRPs) and DPDK (O-RAN fronthaul, ACC100 through bbdev); DPDK again with its CUDA GPU driver
FROM deps AS uhd
ARG UHD_VERSION
ARG MARCH
ARG NUM_JOBS
RUN /opt/ocudu-scripts/build_uhd.sh "${UHD_VERSION}" "-march=${MARCH}" "${NUM_JOBS}"

FROM deps AS dpdk
ARG DPDK_VERSION
ARG MARCH
ARG NUM_JOBS
RUN /opt/ocudu-scripts/build_dpdk.sh "${DPDK_VERSION}" "-Dcpu_instruction_set=${MARCH}" "${NUM_JOBS}" && \
    { find /opt/dpdk -name 'librte_baseband_acc.so*' | grep -q . || { echo "DPDK built without its ACC100 driver" >&2; exit 1; }; }

FROM deps-gpu AS dpdk-gpu
ARG DPDK_VERSION
ARG MARCH
ARG NUM_JOBS
# DPDK builds its gpu/cuda driver only when it finds cuda.h. DPDK 25.11's driver uses the unversioned PFN_cu*
# typedefs that CUDA 13 dropped, so it is built against CUDA 12.9's driver headers: it loads libcuda at run time, and
# a CUDA 13 driver still serves the CUDA 12 API. Only DPDK uses these headers; OCUDU compiles with the image's CUDA 13.2.
RUN apt-get update && \
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends cuda-driver-dev-12-9 cuda-cudart-dev-12-9 && \
    rm -rf /var/lib/apt/lists/* && \
    /opt/ocudu-scripts/build_dpdk.sh "${DPDK_VERSION}" "-Dcpu_instruction_set=${MARCH} -Dc_args=-I/usr/local/cuda-12.9/include" "${NUM_JOBS}" && \
    { find /opt/dpdk -name 'librte_gpu_cuda.so*' | grep -q . || { echo "DPDK built without its CUDA GPU driver" >&2; exit 1; }; } && \
    { find /opt/dpdk -name 'librte_baseband_acc.so*' | grep -q . || { echo "DPDK built without its ACC100 driver" >&2; exit 1; }; }

# ---- the four compile runs
FROM deps AS build-cpu
ARG UHD_VERSION
ARG DPDK_VERSION
ARG MARCH
ARG NUM_JOBS
COPY --from=uhd /opt/uhd/${UHD_VERSION} /opt/uhd/${UHD_VERSION}
COPY --from=dpdk /opt/dpdk/${DPDK_VERSION} /opt/dpdk/${DPDK_VERSION}
ENV UHD_DIR=/opt/uhd/${UHD_VERSION} DPDK_DIR=/opt/dpdk/${DPDK_VERSION}
COPY --from=source /src /src
COPY ocudu-build.sh /usr/local/bin/
RUN ocudu-build.sh DYNAMIC "gnb ocu odu"

FROM deps AS build-cpu-fapi
ARG UHD_VERSION
ARG DPDK_VERSION
ARG MARCH
ARG NUM_JOBS
COPY --from=uhd /opt/uhd/${UHD_VERSION} /opt/uhd/${UHD_VERSION}
COPY --from=dpdk /opt/dpdk/${DPDK_VERSION} /opt/dpdk/${DPDK_VERSION}
ENV UHD_DIR=/opt/uhd/${UHD_VERSION} DPDK_DIR=/opt/dpdk/${DPDK_VERSION}
COPY --from=source /src /src
COPY ocudu-build.sh /usr/local/bin/
# the prebuilt xSM transport library (include/ocudu/xsm/libxsm.so) links against libhugetlbfs
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends libhugetlbfs-dev && \
    rm -rf /var/lib/apt/lists/*
RUN ocudu-build.sh SPLIT_FAPI "odu_high odu_low_fapi"

FROM deps-gpu AS build-gpu-prach
ARG UHD_VERSION
ARG DPDK_VERSION
ARG MARCH
ARG NUM_JOBS
ARG CUDA_ARCHS
ARG MATHDX
COPY --from=uhd /opt/uhd/${UHD_VERSION} /opt/uhd/${UHD_VERSION}
COPY --from=dpdk-gpu /opt/dpdk/${DPDK_VERSION} /opt/dpdk/${DPDK_VERSION}
ENV UHD_DIR=/opt/uhd/${UHD_VERSION} DPDK_DIR=/opt/dpdk/${DPDK_VERSION}
COPY --from=source /src /src
COPY ocudu-build.sh /usr/local/bin/
RUN ocudu-build.sh DYNAMIC "gnb odu" -DENABLE_DFT_GPU=ON \
      "-DCMAKE_CUDA_ARCHITECTURES=${CUDA_ARCHS}" "-DCMAKE_PREFIX_PATH=/opt/${MATHDX}/nvidia/mathdx/26.03"

FROM deps-gpu AS build-gpu-fh
ARG UHD_VERSION
ARG DPDK_VERSION
ARG MARCH
ARG NUM_JOBS
ARG CUDA_ARCHS
ARG MATHDX
COPY --from=uhd /opt/uhd/${UHD_VERSION} /opt/uhd/${UHD_VERSION}
COPY --from=dpdk-gpu /opt/dpdk/${DPDK_VERSION} /opt/dpdk/${DPDK_VERSION}
ENV UHD_DIR=/opt/uhd/${UHD_VERSION} DPDK_DIR=/opt/dpdk/${DPDK_VERSION}
COPY --from=source /src /src
COPY ocudu-build.sh /usr/local/bin/
RUN ocudu-build.sh DYNAMIC "gnb odu" -DENABLE_GPU_FRONTHAUL=ON \
      "-DCMAKE_CUDA_ARCHITECTURES=${CUDA_ARCHS}" "-DCMAKE_PREFIX_PATH=/opt/${MATHDX}/nvidia/mathdx/26.03"

FROM deps-gpu AS build-gpu-fapi-prach
ARG UHD_VERSION
ARG DPDK_VERSION
ARG MARCH
ARG NUM_JOBS
ARG CUDA_ARCHS
ARG MATHDX
COPY --from=uhd /opt/uhd/${UHD_VERSION} /opt/uhd/${UHD_VERSION}
COPY --from=dpdk-gpu /opt/dpdk/${DPDK_VERSION} /opt/dpdk/${DPDK_VERSION}
ENV UHD_DIR=/opt/uhd/${UHD_VERSION} DPDK_DIR=/opt/dpdk/${DPDK_VERSION}
COPY --from=source /src /src
COPY ocudu-build.sh /usr/local/bin/
# the prebuilt xSM transport library (include/ocudu/xsm/libxsm.so) links against libhugetlbfs
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends libhugetlbfs-dev && \
    rm -rf /var/lib/apt/lists/*
RUN ocudu-build.sh SPLIT_FAPI "odu_low_fapi" -DENABLE_DFT_GPU=ON \
      "-DCMAKE_CUDA_ARCHITECTURES=${CUDA_ARCHS}" "-DCMAKE_PREFIX_PATH=/opt/${MATHDX}/nvidia/mathdx/26.03"

FROM deps-gpu AS build-gpu-fapi-fh
ARG UHD_VERSION
ARG DPDK_VERSION
ARG MARCH
ARG NUM_JOBS
ARG CUDA_ARCHS
ARG MATHDX
COPY --from=uhd /opt/uhd/${UHD_VERSION} /opt/uhd/${UHD_VERSION}
COPY --from=dpdk-gpu /opt/dpdk/${DPDK_VERSION} /opt/dpdk/${DPDK_VERSION}
ENV UHD_DIR=/opt/uhd/${UHD_VERSION} DPDK_DIR=/opt/dpdk/${DPDK_VERSION}
COPY --from=source /src /src
COPY ocudu-build.sh /usr/local/bin/
# the prebuilt xSM transport library (include/ocudu/xsm/libxsm.so) links against libhugetlbfs
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends libhugetlbfs-dev && \
    rm -rf /var/lib/apt/lists/*
RUN ocudu-build.sh SPLIT_FAPI "odu_low_fapi" -DENABLE_GPU_FRONTHAUL=ON \
      "-DCMAKE_CUDA_ARCHITECTURES=${CUDA_ARCHS}" "-DCMAKE_PREFIX_PATH=/opt/${MATHDX}/nvidia/mathdx/26.03"

# ---- what every image runs on: CPU images on Ubuntu, GPU images on NVIDIA's CUDA runtime
FROM ubuntu:${OS_VERSION} AS runtime-cpu
ARG UHD_VERSION
ARG DPDK_VERSION
ARG MARCH
ARG OCUDU_RAN_BRANCH
ARG OCUDU_RAN_REF
COPY --from=uhd /opt/uhd/${UHD_VERSION} /opt/uhd/${UHD_VERSION}
COPY --from=dpdk /opt/dpdk/${DPDK_VERSION} /opt/dpdk/${DPDK_VERSION}
COPY --from=deps /opt/ocudu-scripts/ /usr/local/etc/ocudu-scripts/
COPY runtime-setup.sh tossi-ran-finish /usr/local/sbin/
ENV PATH=${PATH}:/opt/uhd/${UHD_VERSION}/bin UHD_IMAGES_DIR=/usr/local/share/uhd/images
RUN runtime-setup.sh
COPY --from=source /src/include/ocudu/xsm/libxsm.so /usr/local/lib/libxsm.so
COPY --from=source /src/configs/ /etc/tossi-ran/configs/
COPY --from=source /src/LICENSE /licenses/LICENSE
LABEL org.opencontainers.image.source="https://github.com/TOSSI-Foundation/OCUDU-RAN" \
      org.opencontainers.image.ref.name="${OCUDU_RAN_BRANCH}" \
      org.opencontainers.image.revision="${OCUDU_RAN_REF}" \
      org.opencontainers.image.licenses="BSD-3-Clause-Open-MPI" \
      tossi.ran.march="${MARCH}"

FROM nvidia/cuda:${CUDA_VERSION}-runtime-ubuntu${OS_VERSION} AS runtime-gpu
ARG UHD_VERSION
ARG DPDK_VERSION
ARG MARCH
ARG OCUDU_RAN_BRANCH
ARG OCUDU_RAN_REF
COPY --from=uhd /opt/uhd/${UHD_VERSION} /opt/uhd/${UHD_VERSION}
COPY --from=dpdk-gpu /opt/dpdk/${DPDK_VERSION} /opt/dpdk/${DPDK_VERSION}
COPY --from=deps /opt/ocudu-scripts/ /usr/local/etc/ocudu-scripts/
COPY runtime-setup.sh tossi-ran-finish /usr/local/sbin/
ENV PATH=${PATH}:/opt/uhd/${UHD_VERSION}/bin UHD_IMAGES_DIR=/usr/local/share/uhd/images
RUN runtime-setup.sh
COPY --from=source /src/include/ocudu/xsm/libxsm.so /usr/local/lib/libxsm.so
COPY --from=source /src/configs/ /etc/tossi-ran/configs/
COPY --from=source /src/LICENSE /licenses/LICENSE
LABEL org.opencontainers.image.source="https://github.com/TOSSI-Foundation/OCUDU-RAN" \
      org.opencontainers.image.ref.name="${OCUDU_RAN_BRANCH}" \
      org.opencontainers.image.revision="${OCUDU_RAN_REF}" \
      org.opencontainers.image.licenses="BSD-3-Clause-Open-MPI" \
      tossi.ran.march="${MARCH}"

# ---- dApps (TOSSI-RAN branch dapp_class_bc, the OCUDU dApp runtime ported from DeepSig's platform): the DU and gNB
# with the dApp runtime (Class B: the MAC scheduler hook every slot; Class C: the UL spectrum and SRS hooks; E3, the
# management and data interface), their tools, the SDK's reference packages and an E3 bridge. Build contexts beside
# ocudu-ran: ocudu-ran-dapp = the TOSSI-RAN dApp repository, dapp-sdk = the OCUDU dApp SDK. Only committed refs.

FROM source AS source-dapp
ARG OCUDU_RAN_DAPP_BRANCH
ARG OCUDU_RAN_DAPP_REF
RUN --mount=type=bind,from=ocudu-ran-dapp,target=/mnt/ocudu-ran-dapp \
    rm -rf /src && \
    git clone -q --no-local --branch "${OCUDU_RAN_DAPP_BRANCH}" /mnt/ocudu-ran-dapp /src && \
    git -C /src checkout -q --detach "${OCUDU_RAN_DAPP_REF}"

FROM source AS source-dapp-sdk
ARG DAPP_SDK_REF
RUN --mount=type=bind,from=dapp-sdk,target=/mnt/dapp-sdk \
    git clone -q --no-local /mnt/dapp-sdk /sdk && git -C /sdk checkout -q --detach "${DAPP_SDK_REF}"

# FlatBuffers >= 22 for Class C (its publication schema) and E3's data profile: with Ubuntu's flatc, or none, the dApp
# build leaves Class C out without an error (lib/dapp/CMakeLists.txt)
FROM deps AS flatbuffers
ARG FLATBUFFERS_VERSION
ARG NUM_JOBS
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends git ca-certificates && \
    rm -rf /var/lib/apt/lists/* && \
    git clone -q --depth 1 --branch "v${FLATBUFFERS_VERSION}" https://github.com/google/flatbuffers.git /tmp/fb && \
    cmake -S /tmp/fb -B /tmp/fb/build -DCMAKE_BUILD_TYPE=Release -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
      -DFLATBUFFERS_BUILD_TESTS=OFF -DCMAKE_INSTALL_PREFIX=/opt/flatbuffers && \
    cmake --build /tmp/fb/build -j"${NUM_JOBS}" && cmake --install /tmp/fb/build && rm -rf /tmp/fb

FROM deps AS build-cpu-dapp
ARG UHD_VERSION
ARG DPDK_VERSION
ARG MARCH
ARG NUM_JOBS
COPY --from=uhd /opt/uhd/${UHD_VERSION} /opt/uhd/${UHD_VERSION}
COPY --from=dpdk /opt/dpdk/${DPDK_VERSION} /opt/dpdk/${DPDK_VERSION}
COPY --from=flatbuffers /opt/flatbuffers /opt/flatbuffers
ENV UHD_DIR=/opt/uhd/${UHD_VERSION} DPDK_DIR=/opt/dpdk/${DPDK_VERSION}
# E3's SCTP, and the tools the build compiles its asn1c (third_party/asn1c, the E3 ASN.1 codec) with
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends libsctp-dev \
      autoconf automake libtool bison flex && \
    rm -rf /var/lib/apt/lists/*
COPY --from=source-dapp /src /src
COPY ocudu-build.sh /usr/local/bin/
# the explicit FlatBuffers paths keep CMake off any older flatc; MKL off (the images carry no MKL)
RUN ocudu-build.sh DYNAMIC "gnb odu ocudu-dappctl ocudu-dapp-preflight ocudu-dapp-package" \
      -DENABLE_DAPP=ON -DENABLE_E3=ON -DENABLE_E3_ASN1_CODEC=ON -DENABLE_MKL=OFF \
      -DCMAKE_PREFIX_PATH=/opt/flatbuffers \
      -DFLATC_EXECUTABLE=/opt/flatbuffers/bin/flatc -DOCUDU_FLATC_EXECUTABLE=/opt/flatbuffers/bin/flatc \
      -DFLATBUFFERS_INCLUDE_DIR=/opt/flatbuffers/include -DOCUDU_FLATBUFFERS_INCLUDE_DIR=/opt/flatbuffers/include \
      -DOCUDU_FLATBUFFERS_LIBRARY=/opt/flatbuffers/lib/libflatbuffers.a && \
    { test -f /src/build/lib/dapp/generated/class-c-publication-v1_generated.h || \
      { echo "Class C was compiled out (no FlatBuffers schema output)" >&2; exit 1; }; }
# the dApp SDK (headers, CMake package, E3 libraries, Python client, schemas) the reference packages build against
# (ocudu_dapp_sdk itself is an interface library: headers, nothing to make)
RUN make -C /src/build -j"${NUM_JOBS}" ocudu_dapp_management ocudu_dapp_e3sm_asn1 ocudu_dapp_libe3_asn1 \
      ocudu_dapp_e3_codec ocudu_dapp_e3_client ocudu_dapp_e3ap_codec && \
    cmake --install /src/build --component dapp_sdk --prefix /opt/ocudu

# the SDK's reference packages, built against that runtime; stage-refs.py keeps the ones this port runs (catalog.json)
FROM build-cpu-dapp AS build-dapp-refs
ARG NUM_JOBS
COPY --from=source-dapp-sdk /sdk /sdk
RUN cmake -S /sdk -B /sdk/build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
      "-DCMAKE_PREFIX_PATH=/opt/ocudu;/opt/flatbuffers" -DOCUDU_DAPP_REF_EXTRAS=ON \
      -DOCUDU_DAPP_BUILD_CUDA_EXAMPLES=OFF -DOCUDU_DAPP_BUILD_PYTHON_CLASS_C=OFF && \
    cmake --build /sdk/build -j"${NUM_JOBS}"
COPY dapp/stage-refs.py /usr/local/bin/
RUN python3 /usr/local/bin/stage-refs.py /sdk/build /dapps

# tossi-dapp-refs: the reference packages (artifact, manifest, SBOM) and catalog.json at /dapps; the DU chart's
# dapp-catalog init container copies the ones a stack uses into its catalog
FROM busybox:1.36 AS tossi-dapp-refs
ARG OCUDU_RAN_DAPP_REF
ARG DAPP_SDK_REF
COPY --from=build-dapp-refs /dapps /dapps
LABEL org.opencontainers.image.title="tossi-dapp-refs" tossi.dapp.ran-ref="${OCUDU_RAN_DAPP_REF}" \
      tossi.dapp.sdk-ref="${DAPP_SDK_REF}"

# tossi-dapp-e3bridge: a sidecar of the dApp DU. E3 has no authentication, so it stays on the pod's loopback: the
# bridge subscribes there (SCTP 127.0.0.1:36423) and serves what it sees over HTTP (:8110 /health, /summary)
FROM python:3.12-slim AS tossi-dapp-e3bridge
ARG OCUDU_RAN_DAPP_REF
RUN pip install --no-cache-dir asn1tools numpy flatbuffers
COPY --from=source-dapp /src/python /opt/ocudu/python
COPY --from=source-dapp /src/schemas/e3 /opt/ocudu/schemas/e3
COPY dapp/e3bridge.py /opt/ocudu/e3bridge.py
ENV PYTHONPATH=/opt/ocudu/python OCUDU_E3_SCHEMA_DIR=/opt/ocudu/schemas/e3 PYTHONUNBUFFERED=1
LABEL org.opencontainers.image.title="tossi-dapp-e3bridge" tossi.dapp.ran-ref="${OCUDU_RAN_DAPP_REF}"
USER 1000
EXPOSE 8110
ENTRYPOINT ["python3", "/opt/ocudu/e3bridge.py"]

# ---- the images, named as in the TOSSI-RAN image sheet (generated by build.py gen)

FROM runtime-cpu AS tossi-ran-cu
COPY --from=build-cpu /opt/tossi-ran/bin/ocu /usr/local/bin/ocu
RUN tossi-ran-finish ocu cu.yml
LABEL org.opencontainers.image.title="tossi-ran-cu"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/ocu"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-commercial-du
COPY --from=build-cpu /opt/tossi-ran/bin/odu /usr/local/bin/odu
RUN tossi-ran-finish odu
LABEL org.opencontainers.image.title="tossi-ran-commercial-du"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-commercial-du-acc100
COPY --from=build-cpu /opt/tossi-ran/bin/odu /usr/local/bin/odu
RUN tossi-ran-finish odu
LABEL org.opencontainers.image.title="tossi-ran-commercial-du-acc100"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-sdr-du
COPY --from=build-cpu /opt/tossi-ran/bin/odu /usr/local/bin/odu
RUN tossi-ran-finish odu du_rf_b200_tdd_n78_20mhz.yml
LABEL org.opencontainers.image.title="tossi-ran-sdr-du"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-rfsim-du
COPY --from=build-cpu /opt/tossi-ran/bin/odu /usr/local/bin/odu
RUN tossi-ran-finish odu
LABEL org.opencontainers.image.title="tossi-ran-rfsim-du"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-rfsim-du-sionna
COPY --from=build-cpu /opt/tossi-ran/bin/odu /usr/local/bin/odu
RUN tossi-ran-finish odu du_sionna_rfsim_n78_40mhz.yaml
LABEL org.opencontainers.image.title="tossi-ran-rfsim-du-sionna"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-commercial-mono
COPY --from=build-cpu /opt/tossi-ran/bin/gnb /usr/local/bin/gnb
RUN tossi-ran-finish gnb gnb_ru_ran550_tdd_n78_100mhz_4x2.yml
LABEL org.opencontainers.image.title="tossi-ran-commercial-mono"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/gnb"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-commercial-mono-acc100
COPY --from=build-cpu /opt/tossi-ran/bin/gnb /usr/local/bin/gnb
RUN tossi-ran-finish gnb
LABEL org.opencontainers.image.title="tossi-ran-commercial-mono-acc100"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/gnb"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-sdr-mono
COPY --from=build-cpu /opt/tossi-ran/bin/gnb /usr/local/bin/gnb
RUN tossi-ran-finish gnb gnb_rf_b200_tdd_n78_20mhz.yml
LABEL org.opencontainers.image.title="tossi-ran-sdr-mono"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/gnb"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-rfsim-mono
COPY --from=build-cpu /opt/tossi-ran/bin/gnb /usr/local/bin/gnb
RUN tossi-ran-finish gnb gnb_rfsim.yaml
LABEL org.opencontainers.image.title="tossi-ran-rfsim-mono"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/gnb"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-rfsim-mono-sionna
COPY --from=build-cpu /opt/tossi-ran/bin/gnb /usr/local/bin/gnb
RUN tossi-ran-finish gnb gnb_sionna_rfsim.yaml
LABEL org.opencontainers.image.title="tossi-ran-rfsim-mono-sionna"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/gnb"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-commercial-du-fapi
COPY --from=build-cpu-fapi /opt/tossi-ran/bin/odu_high /usr/local/bin/odu_high
RUN tossi-ran-finish odu_high
LABEL org.opencontainers.image.title="tossi-ran-commercial-du-fapi"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu_high"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-sdr-du-fapi
COPY --from=build-cpu-fapi /opt/tossi-ran/bin/odu_high /usr/local/bin/odu_high
RUN tossi-ran-finish odu_high
LABEL org.opencontainers.image.title="tossi-ran-sdr-du-fapi"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu_high"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-rfsim-du-fapi
COPY --from=build-cpu-fapi /opt/tossi-ran/bin/odu_high /usr/local/bin/odu_high
RUN tossi-ran-finish odu_high
LABEL org.opencontainers.image.title="tossi-ran-rfsim-du-fapi"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu_high"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-commercial-l1-fapi
COPY --from=build-cpu-fapi /opt/tossi-ran/bin/odu_low /usr/local/bin/odu_low
RUN tossi-ran-finish odu_low
LABEL org.opencontainers.image.title="tossi-ran-commercial-l1-fapi"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu_low"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-commercial-l1-fapi-acc100
COPY --from=build-cpu-fapi /opt/tossi-ran/bin/odu_low /usr/local/bin/odu_low
RUN tossi-ran-finish odu_low
LABEL org.opencontainers.image.title="tossi-ran-commercial-l1-fapi-acc100"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu_low"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-sdr-l1-fapi
COPY --from=build-cpu-fapi /opt/tossi-ran/bin/odu_low /usr/local/bin/odu_low
RUN tossi-ran-finish odu_low
LABEL org.opencontainers.image.title="tossi-ran-sdr-l1-fapi"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu_low"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-sdr-l1-fapi-acc100
COPY --from=build-cpu-fapi /opt/tossi-ran/bin/odu_low /usr/local/bin/odu_low
RUN tossi-ran-finish odu_low
LABEL org.opencontainers.image.title="tossi-ran-sdr-l1-fapi-acc100"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu_low"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-rfsim-l1-fapi
COPY --from=build-cpu-fapi /opt/tossi-ran/bin/odu_low /usr/local/bin/odu_low
RUN tossi-ran-finish odu_low
LABEL org.opencontainers.image.title="tossi-ran-rfsim-l1-fapi"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu_low"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-rfsim-l1-fapi-acc100
COPY --from=build-cpu-fapi /opt/tossi-ran/bin/odu_low /usr/local/bin/odu_low
RUN tossi-ran-finish odu_low
LABEL org.opencontainers.image.title="tossi-ran-rfsim-l1-fapi-acc100"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu_low"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-gpu AS tossi-ran-commercial-du-gpu-prach
COPY --from=build-gpu-prach /opt/tossi-ran/bin/odu /usr/local/bin/odu
RUN tossi-ran-finish odu
LABEL org.opencontainers.image.title="tossi-ran-commercial-du-gpu-prach"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-gpu AS tossi-ran-commercial-du-gpu-inline
COPY --from=build-gpu-fh /opt/tossi-ran/bin/odu /usr/local/bin/odu
RUN tossi-ran-finish odu
LABEL org.opencontainers.image.title="tossi-ran-commercial-du-gpu-inline"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-gpu AS tossi-ran-commercial-mono-gpu-prach
COPY --from=build-gpu-prach /opt/tossi-ran/bin/gnb /usr/local/bin/gnb
RUN tossi-ran-finish gnb
LABEL org.opencontainers.image.title="tossi-ran-commercial-mono-gpu-prach"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/gnb"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-gpu AS tossi-ran-commercial-mono-gpu-inline
COPY --from=build-gpu-fh /opt/tossi-ran/bin/gnb /usr/local/bin/gnb
RUN tossi-ran-finish gnb gpu_inline_acc_gnb.yml
LABEL org.opencontainers.image.title="tossi-ran-commercial-mono-gpu-inline"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/gnb"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-gpu AS tossi-ran-commercial-l1-fapi-gpu-prach
COPY --from=build-gpu-fapi-prach /opt/tossi-ran/bin/odu_low /usr/local/bin/odu_low
RUN tossi-ran-finish odu_low
LABEL org.opencontainers.image.title="tossi-ran-commercial-l1-fapi-gpu-prach"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu_low"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-gpu AS tossi-ran-commercial-l1-fapi-gpu-inline
COPY --from=build-gpu-fapi-fh /opt/tossi-ran/bin/odu_low /usr/local/bin/odu_low
RUN tossi-ran-finish odu_low
LABEL org.opencontainers.image.title="tossi-ran-commercial-l1-fapi-gpu-inline"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu_low"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-gpu AS tossi-ran-sdr-l1-fapi-gpu-prach
COPY --from=build-gpu-fapi-prach /opt/tossi-ran/bin/odu_low /usr/local/bin/odu_low
RUN tossi-ran-finish odu_low
LABEL org.opencontainers.image.title="tossi-ran-sdr-l1-fapi-gpu-prach"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu_low"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-gpu AS tossi-ran-rfsim-l1-fapi-gpu-prach
COPY --from=build-gpu-fapi-prach /opt/tossi-ran/bin/odu_low /usr/local/bin/odu_low
RUN tossi-ran-finish odu_low
LABEL org.opencontainers.image.title="tossi-ran-rfsim-l1-fapi-gpu-prach"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu_low"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

# ---- the dApp images (generated by build.py gen)

FROM runtime-cpu AS tossi-ran-commercial-du-dapp
ARG OCUDU_RAN_DAPP_BRANCH
ARG OCUDU_RAN_DAPP_REF
COPY --from=build-cpu-dapp /opt/tossi-ran/bin/odu /usr/local/bin/odu
COPY --from=build-cpu-dapp /opt/tossi-ran/bin/ocudu-dappctl /opt/tossi-ran/bin/ocudu-dapp-preflight /opt/tossi-ran/bin/ocudu-dapp-package /usr/local/bin/
COPY --from=source-dapp /src/configs/dapp_rfsim/ /etc/tossi-ran/configs/dapp_rfsim/
RUN tossi-ran-finish odu && install -d -o root -g root -m 0755 /opt/ocudu/dapps &&     ! ldd /usr/local/bin/ocudu-dappctl /usr/local/bin/ocudu-dapp-preflight /usr/local/bin/ocudu-dapp-package | grep "not found"
LABEL org.opencontainers.image.title="tossi-ran-commercial-du-dapp" org.opencontainers.image.ref.name="${OCUDU_RAN_DAPP_BRANCH}"       org.opencontainers.image.revision="${OCUDU_RAN_DAPP_REF}"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-sdr-du-dapp
ARG OCUDU_RAN_DAPP_BRANCH
ARG OCUDU_RAN_DAPP_REF
COPY --from=build-cpu-dapp /opt/tossi-ran/bin/odu /usr/local/bin/odu
COPY --from=build-cpu-dapp /opt/tossi-ran/bin/ocudu-dappctl /opt/tossi-ran/bin/ocudu-dapp-preflight /opt/tossi-ran/bin/ocudu-dapp-package /usr/local/bin/
COPY --from=source-dapp /src/configs/dapp_rfsim/ /etc/tossi-ran/configs/dapp_rfsim/
RUN tossi-ran-finish odu du_rf_b200_tdd_n78_20mhz.yml && install -d -o root -g root -m 0755 /opt/ocudu/dapps &&     ! ldd /usr/local/bin/ocudu-dappctl /usr/local/bin/ocudu-dapp-preflight /usr/local/bin/ocudu-dapp-package | grep "not found"
LABEL org.opencontainers.image.title="tossi-ran-sdr-du-dapp" org.opencontainers.image.ref.name="${OCUDU_RAN_DAPP_BRANCH}"       org.opencontainers.image.revision="${OCUDU_RAN_DAPP_REF}"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-rfsim-du-dapp
ARG OCUDU_RAN_DAPP_BRANCH
ARG OCUDU_RAN_DAPP_REF
COPY --from=build-cpu-dapp /opt/tossi-ran/bin/odu /usr/local/bin/odu
COPY --from=build-cpu-dapp /opt/tossi-ran/bin/ocudu-dappctl /opt/tossi-ran/bin/ocudu-dapp-preflight /opt/tossi-ran/bin/ocudu-dapp-package /usr/local/bin/
COPY --from=source-dapp /src/configs/dapp_rfsim/ /etc/tossi-ran/configs/dapp_rfsim/
RUN tossi-ran-finish odu && install -d -o root -g root -m 0755 /opt/ocudu/dapps &&     ! ldd /usr/local/bin/ocudu-dappctl /usr/local/bin/ocudu-dapp-preflight /usr/local/bin/ocudu-dapp-package | grep "not found"
LABEL org.opencontainers.image.title="tossi-ran-rfsim-du-dapp" org.opencontainers.image.ref.name="${OCUDU_RAN_DAPP_BRANCH}"       org.opencontainers.image.revision="${OCUDU_RAN_DAPP_REF}"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/odu"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-commercial-mono-dapp
ARG OCUDU_RAN_DAPP_BRANCH
ARG OCUDU_RAN_DAPP_REF
COPY --from=build-cpu-dapp /opt/tossi-ran/bin/gnb /usr/local/bin/gnb
COPY --from=build-cpu-dapp /opt/tossi-ran/bin/ocudu-dappctl /opt/tossi-ran/bin/ocudu-dapp-preflight /opt/tossi-ran/bin/ocudu-dapp-package /usr/local/bin/
COPY --from=source-dapp /src/configs/dapp_rfsim/ /etc/tossi-ran/configs/dapp_rfsim/
RUN tossi-ran-finish gnb && install -d -o root -g root -m 0755 /opt/ocudu/dapps &&     ! ldd /usr/local/bin/ocudu-dappctl /usr/local/bin/ocudu-dapp-preflight /usr/local/bin/ocudu-dapp-package | grep "not found"
LABEL org.opencontainers.image.title="tossi-ran-commercial-mono-dapp" org.opencontainers.image.ref.name="${OCUDU_RAN_DAPP_BRANCH}"       org.opencontainers.image.revision="${OCUDU_RAN_DAPP_REF}"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/gnb"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-sdr-mono-dapp
ARG OCUDU_RAN_DAPP_BRANCH
ARG OCUDU_RAN_DAPP_REF
COPY --from=build-cpu-dapp /opt/tossi-ran/bin/gnb /usr/local/bin/gnb
COPY --from=build-cpu-dapp /opt/tossi-ran/bin/ocudu-dappctl /opt/tossi-ran/bin/ocudu-dapp-preflight /opt/tossi-ran/bin/ocudu-dapp-package /usr/local/bin/
COPY --from=source-dapp /src/configs/dapp_rfsim/ /etc/tossi-ran/configs/dapp_rfsim/
RUN tossi-ran-finish gnb gnb_rf_b200_tdd_n78_20mhz.yml && install -d -o root -g root -m 0755 /opt/ocudu/dapps &&     ! ldd /usr/local/bin/ocudu-dappctl /usr/local/bin/ocudu-dapp-preflight /usr/local/bin/ocudu-dapp-package | grep "not found"
LABEL org.opencontainers.image.title="tossi-ran-sdr-mono-dapp" org.opencontainers.image.ref.name="${OCUDU_RAN_DAPP_BRANCH}"       org.opencontainers.image.revision="${OCUDU_RAN_DAPP_REF}"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/gnb"]
CMD ["-c", "/etc/tossi-ran/config.yml"]

FROM runtime-cpu AS tossi-ran-rfsim-mono-dapp
ARG OCUDU_RAN_DAPP_BRANCH
ARG OCUDU_RAN_DAPP_REF
COPY --from=build-cpu-dapp /opt/tossi-ran/bin/gnb /usr/local/bin/gnb
COPY --from=build-cpu-dapp /opt/tossi-ran/bin/ocudu-dappctl /opt/tossi-ran/bin/ocudu-dapp-preflight /opt/tossi-ran/bin/ocudu-dapp-package /usr/local/bin/
COPY --from=source-dapp /src/configs/dapp_rfsim/ /etc/tossi-ran/configs/dapp_rfsim/
RUN tossi-ran-finish gnb gnb_rfsim.yaml && install -d -o root -g root -m 0755 /opt/ocudu/dapps &&     ! ldd /usr/local/bin/ocudu-dappctl /usr/local/bin/ocudu-dapp-preflight /usr/local/bin/ocudu-dapp-package | grep "not found"
LABEL org.opencontainers.image.title="tossi-ran-rfsim-mono-dapp" org.opencontainers.image.ref.name="${OCUDU_RAN_DAPP_BRANCH}"       org.opencontainers.image.revision="${OCUDU_RAN_DAPP_REF}"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/gnb"]
CMD ["-c", "/etc/tossi-ran/config.yml"]
