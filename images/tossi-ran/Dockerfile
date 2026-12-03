# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

# TOSSI RAN: gnb, ocu (CU) and odu (DU) with every radio the tossi-ran chart drives, plus ru_emulator.
#
#   radio.mode  driver                               needs
#   rfsim       OAI rfsimulator (TOSSI OCUDU-RAN)    -DENABLE_RFSIM=On
#   zmq         ZeroMQ                               libzmq
#   split8      UHD (USRP B2xx, X3xx, N3xx, X4xx)    UHD, built here as upstream does
#   split7_2    Open Fronthaul, DPDK or raw sockets  DPDK, built here as upstream does
#
# Follows the upstream OCUDU image (OCUDU-RAN docker/Dockerfile), so the chart runs it like the
# published gnb images: UHD and DPDK from source at the upstream versions, installed under
# /opt and registered with ld.so (file capabilities put ld.so in secure mode, which ignores
# LD_LIBRARY_PATH); gnb in /usr/local/bin with file capabilities
# (cap_sys_nice,cap_ipc_lock,cap_perfmon), because the chart runs it as a non-root uid;
# catatonit as PID 1 (the chart's initCommand), curl, procps (probes use pgrep).
# Differences: one image with all radios rather than one per radio, the TOSSI rfsimulator,
# the B2xx FPGA images baked in (UHD loads them at every start; other USRPs keep theirs in
# flash), and this project's build fix (patches/).
#
# Build from the root of this project (the patch is copied from patches/), on a host with
# internet access: the build downloads Ubuntu packages, UHD from GitHub, DPDK from
# fast.dpdk.org, meson from PyPI and the UHD images from files.ettus.com.
#
# kriish's dev_26_10 (OCUDU 26.10 + TOSSI features), from a local git repository, the default.
# Only the committed OCUDU_RAN_REF is built, never uncommitted changes in that repository:
#   docker build -f images/tossi-ran/Dockerfile \
#     --build-context ocudu-ran=OCUDU-RAN-BACKUP/OCUDU-RAN \
#     -t localhost/tossi-ran:ubuntu-24.04-avx2-0fc9ea0 .
#
# From a git server instead (TOSSI GitHub, branch rfsim, pre-26.10):
#   docker build -f images/tossi-ran/Dockerfile \
#     --build-arg OCUDU_RAN_SOURCE=git --build-arg OCUDU_RAN_BRANCH=rfsim \
#     --build-arg OCUDU_RAN_REF=552c32deb20425f5ed279108c3b26cd5ac0d6d7a \
#     -t localhost/tossi-ran:ubuntu-24.04-avx2-552c32d .
#
# Build args
#   OS_VERSION        Ubuntu release for builders and runtime
#   OCUDU_RAN_SOURCE  local: clone the build context "ocudu-ran"; git: clone OCUDU_RAN_REPO
#   OCUDU_RAN_REPO    Git repository to clone (git), or only the image's source label (local)
#   OCUDU_RAN_BRANCH  Branch that contains OCUDU_RAN_REF
#   OCUDU_RAN_REF     Commit to build
#   UHD_VERSION       UHD release (tag v<version> on github.com/EttusResearch/uhd)
#   DPDK_VERSION      DPDK release (fast.dpdk.org)
#   UHD_IMAGES        uhd_images_downloader -t regex of the FPGA images to bake in; add
#                     x3xx|n3xx to flash those USRPs from the pod without internet
#   MARCH             gcc -march; x86-64-v3 = AVX2 (the chart's default tag), x86-64-v4 for
#                     AVX-512 hosts, native for the build host only
#   NUM_JOBS          Parallel compile jobs, empty for all CPUs

ARG OS_VERSION=24.04
ARG OCUDU_RAN_SOURCE=local
ARG UHD_VERSION=4.9.0.1
ARG DPDK_VERSION=25.11.2
ARG MARCH=x86-64-v3
ARG NUM_JOBS=""

FROM ubuntu:${OS_VERSION} AS source-base

RUN apt-get update && \
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends git ca-certificates && \
    rm -rf /var/lib/apt/lists/*

FROM source-base AS source-git

ARG OCUDU_RAN_REPO=https://github.com/TOSSI-Foundation/OCUDU-RAN.git
ARG OCUDU_RAN_BRANCH=dev_26_10
ARG OCUDU_RAN_REF=0fc9ea011d4897b22c6465678bd3b0c83fb29d39

RUN git clone --branch "${OCUDU_RAN_BRANCH}" "${OCUDU_RAN_REPO}" /src && \
    git -C /src checkout --detach "${OCUDU_RAN_REF}"

# The context's files belong to the build host's user, which git would refuse as "dubious
# ownership" without safe.directory.
FROM source-base AS source-local

ARG OCUDU_RAN_BRANCH=dev_26_10
ARG OCUDU_RAN_REF=0fc9ea011d4897b22c6465678bd3b0c83fb29d39

RUN --mount=type=bind,from=ocudu-ran,target=/mnt/ocudu-ran \
    git config --global --add safe.directory '*' && \
    git clone --branch "${OCUDU_RAN_BRANCH}" /mnt/ocudu-ran /src && \
    git -C /src checkout --detach "${OCUDU_RAN_REF}"

FROM source-${OCUDU_RAN_SOURCE} AS source

# Without ZeroMQ the Sionna channel library fails CMake generation; see the patch header.
COPY patches/OCUDU-RAN/0001-channel-build-sionna-only-with-zeromq.patch /tmp/
RUN git -C /src apply /tmp/0001-channel-build-sionna-only-with-zeromq.patch

# Build dependencies shared by the UHD, DPDK and OCUDU builds. Only the scripts are copied, so
# this layer stays cached across source changes that leave them alone.
FROM ubuntu:${OS_VERSION} AS deps

COPY --from=source /src/docker/scripts/ /opt/ocudu-scripts/
RUN /opt/ocudu-scripts/install_dependencies.sh build && \
    /opt/ocudu-scripts/install_docker_dependencies.sh build

FROM deps AS builder-uhd

ARG UHD_VERSION
ARG MARCH
ARG NUM_JOBS

RUN /opt/ocudu-scripts/install_uhd_dependencies.sh build && \
    /opt/ocudu-scripts/build_uhd.sh "${UHD_VERSION}" "-march=${MARCH}" ${NUM_JOBS}

FROM deps AS builder-dpdk

ARG DPDK_VERSION
ARG MARCH
ARG NUM_JOBS

RUN /opt/ocudu-scripts/install_dpdk_dependencies.sh build && \
    /opt/ocudu-scripts/build_dpdk.sh "${DPDK_VERSION}" "-Dcpu_instruction_set=${MARCH}" ${NUM_JOBS}

FROM deps AS builder

ARG UHD_VERSION
ARG DPDK_VERSION
ARG MARCH
ARG NUM_JOBS

RUN /opt/ocudu-scripts/install_uhd_dependencies.sh build && \
    /opt/ocudu-scripts/install_dpdk_dependencies.sh build && \
    apt-get update && \
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends libzmq3-dev && \
    rm -rf /var/lib/apt/lists/*

COPY --from=builder-uhd /opt/uhd/${UHD_VERSION} /opt/uhd/${UHD_VERSION}
COPY --from=builder-dpdk /opt/dpdk/${DPDK_VERSION} /opt/dpdk/${DPDK_VERSION}
ENV UHD_DIR=/opt/uhd/${UHD_VERSION}
ENV DPDK_DIR=/opt/dpdk/${DPDK_VERSION}
COPY --from=source /src /src

# A radio library that CMake does not find is skipped silently, so the build checks that all
# four drivers made it in; a gNB without one would fail only when that radio.mode is used.
RUN if [ -z "${NUM_JOBS}" ]; then NUM_JOBS=$(nproc); fi && \
    /src/docker/scripts/builder.sh -c gcc -m "-j${NUM_JOBS} gnb ocu odu ru_emulator" \
      -DBUILD_TESTING=False -DENABLE_RFSIM=On -DENABLE_ZEROMQ=On -DENABLE_UHD=On -DENABLE_DPDK=On \
      -DENABLE_WERROR=Off -DMARCH=${MARCH} /src && \
    for lib in rfsimulator zmq uhd; do \
      test -f "/src/build/lib/radio/${lib}/libocudu_radio_${lib}.a" || { echo "radio driver ${lib} not built" >&2; exit 1; }; \
    done && \
    nm /src/build/apps/gnb/gnb | grep -q rte_eal_init || { echo "gnb not linked with DPDK" >&2; exit 1; } && \
    mkdir -p /opt/tossi-ran/bin && \
    cp /src/build/apps/gnb/gnb /src/build/apps/cu/ocu /src/build/apps/du/odu \
       /src/build/apps/examples/ofh/ru_emulator /opt/tossi-ran/bin/ && \
    strip /opt/tossi-ran/bin/* && \
    for b in gnb ocu odu; do /opt/tossi-ran/bin/$b --version || exit 1; done

FROM ubuntu:${OS_VERSION} AS runtime

ARG OCUDU_RAN_REPO=https://github.com/TOSSI-Foundation/OCUDU-RAN.git
ARG OCUDU_RAN_BRANCH=dev_26_10
ARG OCUDU_RAN_REF=0fc9ea011d4897b22c6465678bd3b0c83fb29d39
ARG UHD_VERSION
ARG DPDK_VERSION
ARG UHD_IMAGES=b2xx

LABEL org.opencontainers.image.title="tossi-ran" \
      org.opencontainers.image.description="OCUDU gNB (OCUDU-RAN ${OCUDU_RAN_BRANCH}) with rfsimulator, ZeroMQ, UHD ${UHD_VERSION} and DPDK ${DPDK_VERSION}, and ru_emulator" \
      org.opencontainers.image.source="${OCUDU_RAN_REPO}" \
      org.opencontainers.image.ref.name="${OCUDU_RAN_BRANCH}" \
      org.opencontainers.image.revision="${OCUDU_RAN_REF}" \
      org.opencontainers.image.licenses="BSD-3-Clause-Open-MPI"

COPY --from=builder /opt/uhd/${UHD_VERSION} /opt/uhd/${UHD_VERSION}
COPY --from=builder /opt/dpdk/${DPDK_VERSION} /opt/dpdk/${DPDK_VERSION}
ENV PATH=${PATH}:/opt/uhd/${UHD_VERSION}/bin
ENV UHD_IMAGES_DIR=/usr/local/share/uhd/images

# The same dependency scripts the build used, in run mode; the UHD one also fetches FPGA
# images, so UHD's own runtime packages are installed here and the images below.
COPY --from=builder /opt/ocudu-scripts/ /usr/local/etc/ocudu-scripts/
RUN /usr/local/etc/ocudu-scripts/install_dependencies.sh run && \
    /usr/local/etc/ocudu-scripts/install_dpdk_dependencies.sh run && \
    . /etc/os-release && \
    case "${VERSION_ID}" in \
      24.04) BOOST=1.83.0; BOOST_CHRONO=libboost-chrono1.83.0t64 ;; \
      *)     BOOST=1.90.0; BOOST_CHRONO=libboost-chrono1.90.0 ;; \
    esac && \
    apt-get update && \
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      ${BOOST_CHRONO} libboost-filesystem${BOOST} libboost-program-options${BOOST} \
      libboost-serialization${BOOST} libboost-thread${BOOST} libusb-1.0-0 python3 python3-requests \
      libzmq5 catatonit curl procps libcap2-bin iproute2 ethtool && \
    rm -rf /var/lib/apt/lists/* && \
    mkdir -p "${UHD_IMAGES_DIR}" && \
    uhd_images_downloader -t "${UHD_IMAGES}" -i "${UHD_IMAGES_DIR}"

COPY --from=builder /opt/tossi-ran/bin/ /usr/local/bin/
COPY --from=builder /src/LICENSE /licenses/LICENSE
COPY --from=builder /src/configs/gnb_rfsim.yaml /usr/local/share/tossi-ran/gnb_rfsim.yaml

# Kubernetes' capabilities.add only fills the bounding set of a non-root process; file
# capabilities put them in the effective set at execve(), as in the upstream image.
# A library the run-mode packages did not bring fails the build here, not the pod.
RUN printf '%s\n' \
      /opt/uhd/${UHD_VERSION}/lib /opt/uhd/${UHD_VERSION}/lib64 /opt/uhd/${UHD_VERSION}/lib/x86_64-linux-gnu \
      /opt/dpdk/${DPDK_VERSION}/lib /opt/dpdk/${DPDK_VERSION}/lib64 /opt/dpdk/${DPDK_VERSION}/lib/x86_64-linux-gnu \
      > /etc/ld.so.conf.d/tossi-ran.conf && \
    ldconfig && \
    # The file capabilities of upstream's images (docker/Dockerfile); each chart's
    # securityContext grants at least these, or exec fails with EPERM.
    setcap cap_sys_nice,cap_ipc_lock,cap_perfmon+ep /usr/local/bin/gnb && \
    setcap cap_sys_nice,cap_ipc_lock,cap_perfmon+ep /usr/local/bin/odu && \
    setcap cap_sys_nice,cap_ipc_lock+ep /usr/local/bin/ocu && \
    setcap cap_sys_nice,cap_ipc_lock+ep /usr/local/bin/ru_emulator && \
    getcap /usr/local/bin/gnb /usr/local/bin/odu /usr/local/bin/ocu /usr/local/bin/ru_emulator && \
    for b in gnb ocu odu ru_emulator; do \
      ldd /usr/local/bin/$b; \
      if ldd /usr/local/bin/$b | grep "not found"; then exit 1; fi; \
    done && \
    uhd_config_info --version && \
    ls "${UHD_IMAGES_DIR}"/usrp_b210_fpga.bin

USER 1000
