# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

# tossi-isac-sim: the ISAC simulation service (TOSSI-NMS isac-sim) with the Python environments it runs Sionna, the PHY
# and realsite in, from the exact package lists in envs/ (pip freeze of the GPU host's envs, 2026-11-24).
# Runs on any server: with an NVIDIA GPU (runtimeClassName nvidia) Sionna ray tracing uses it, the driver and OptiX
# coming from the host at run time; without one Sionna runs on the CPU (LLVM). torch is the CPU build: only the
# link-level simulation (comm_link.py, a few LDPC codewords per slot) uses it, and the CUDA build was 5 GB of 6.
#
# Three stages, so nothing deleted ever reaches the image's layers:
#   envs   the four environments (built here from envs/, or ENVS_FROM=<an earlier tossi-isac-sim image> to reuse its)
#   trim   the GPU torch and its CUDA libraries out, the CPU torch in; notebook tools out
#   final  a clean Ubuntu with the runtime libraries and only the trimmed environments, one layer each
ARG ENVS_FROM=envs-build

FROM ubuntu:22.04 AS envs-build
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates curl && rm -rf /var/lib/apt/lists/*
COPY --from=ghcr.io/astral-sh/uv:0.5.11 /uv /usr/local/bin/uv
ENV UV_PYTHON_INSTALL_DIR=/opt/python UV_LINK_MODE=copy UV_NO_CACHE=1
RUN uv python install 3.10 3.11
COPY envs/ /tmp/envs/
RUN uv venv -p 3.11 /opt/envs/sionna && uv pip install -p /opt/envs/sionna/bin/python -r /tmp/envs/sionna.txt
RUN uv venv -p 3.11 /opt/envs/phy \
 && uv pip install -p /opt/envs/phy/bin/python --no-deps --index-url https://download.pytorch.org/whl/cpu "torch==$(sed -n 's/^torch==//p' /tmp/envs/phy.txt)+cpu" \
 && grep -vE '^(torch|triton|nvidia-[^=]*|cuda-[^=]*)==' /tmp/envs/phy.txt > /tmp/phy-cpu.txt \
 && uv pip install -p /opt/envs/phy/bin/python -r /tmp/phy-cpu.txt
RUN uv venv -p 3.10 /opt/envs/realsite && uv pip install -p /opt/envs/realsite/bin/python -r /tmp/envs/realsite.txt
COPY service/requirements.txt /tmp/service-requirements.txt
RUN uv venv -p 3.10 /opt/envs/service && uv pip install -p /opt/envs/service/bin/python -r /tmp/service-requirements.txt

FROM ${ENVS_FROM} AS envs

FROM envs AS trim
COPY envs/notebook-tools.txt /tmp/notebook-tools.txt
# phy: the CPU torch (kept when it is already the CPU build); no CUDA libraries, no triton; the data-science extras no
# code here imports. sionna: Jupyter and its server, from the research host's notebook use.
RUN set -e; P=/opt/envs/phy/bin/python; S=/opt/envs/sionna/bin/python; \
    if ! uv pip list -p $P --format freeze | grep -q '^torch==.*+cpu'; then \
      v=$(uv pip list -p $P --format freeze | sed -n 's/^torch==//p'); \
      uv pip uninstall -p $P $(uv pip list -p $P --format freeze | sed 's/==.*//' | \
        grep -E '^(torch|triton|nvidia-.*|cuda-.*|pandas|pyarrow|scikit-learn|joblib|threadpoolctl|cloudpickle|narwhals)$'); \
      uv pip install -p $P --no-deps --index-url https://download.pytorch.org/whl/cpu "torch==$v+cpu"; \
    fi; \
    drop=$(uv pip list -p $S --format freeze | sed 's/==.*//' | grep -ixF -f /tmp/notebook-tools.txt || true); \
    [ -z "$drop" ] || uv pip uninstall -p $S $drop; \
    find /opt/envs -name __pycache__ -prune -exec rm -rf {} +

# nohugetlb.so (nohugetlb.c): drjit asks for huge pages (MAP_HUGETLB) and gets killed in a pod; built on the final
# image's Ubuntu so it links against the same C library
FROM ubuntu:24.04 AS shim
RUN apt-get update && apt-get install -y --no-install-recommends gcc libc6-dev && rm -rf /var/lib/apt/lists/*
COPY nohugetlb.c /tmp/nohugetlb.c
RUN gcc -O2 -shared -fPIC -o /nohugetlb.so /tmp/nohugetlb.c -ldl

# Ubuntu 24.04 for LLVM 19: drjit 1.5's CPU backend (Sionna ray tracing without a GPU) emits fmaximum, which LLVM 15
# cannot compile for x86 ("Cannot select ... fmaximum"); the environments' Python is uv's own, not the base's
FROM ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates curl libgl1 libglib2.0-0t64 libgomp1 \
      libzmq5 libsm6 libxext6 libatomic1 libllvm19 && rm -rf /var/lib/apt/lists/*
COPY --from=trim /opt/python /opt/python
COPY --from=trim /opt/envs/service /opt/envs/service
COPY --from=trim /opt/envs/realsite /opt/envs/realsite
COPY --from=trim /opt/envs/sionna /opt/envs/sionna
COPY --from=trim /opt/envs/phy /opt/envs/phy
COPY service/ /opt/isac-sim/
COPY --from=shim /nohugetlb.so /usr/local/lib/nohugetlb.so
ENV SKYLINE_SIONNA_PYTHON=/opt/envs/sionna/bin/python SKYLINE_PHY_PYTHON=/opt/envs/phy/bin/python \
    SKYLINE_REALSITE_PYTHON=/opt/envs/realsite/bin/python SKYLINE_ISAC_TOOLS=/opt/isac-sim/isac-tools \
    SKYLINE_SIONNA_MAP=/opt/isac-sim/sionna-map TOSSI_ISAC_SIM_STATE=/var/lib/tossi-isac-sim \
    DRJIT_LIBLLVM_PATH=/usr/lib/x86_64-linux-gnu/libLLVM.so.19.1 NVIDIA_DRIVER_CAPABILITIES=compute,utility,graphics \
    PYTHONUNBUFFERED=1 LD_PRELOAD=/usr/local/lib/nohugetlb.so
WORKDIR /opt/isac-sim
EXPOSE 8110
CMD ["/opt/envs/service/bin/uvicorn", "app.main:app", "--host", "0.0.0.0", "--port", "8110", "--workers", "1"]
