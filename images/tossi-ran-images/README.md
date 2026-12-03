<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# The TOSSI RAN images

This folder builds the 28 TOSSI RAN images (pushed to docker.io/adityagairola23). It is built from one OCUDU-RAN commit,
in six compile runs:

| Compile run | Builds | Used by |
|---|---|---|
| `build-cpu` | `gnb`, `ocu`, `odu` | CU, DU, gNB |
| `build-cpu-fapi` | `odu_high`, `odu_low` (`DU_SPLIT_TYPE=SPLIT_FAPI`) | FAPI split |
| `build-gpu-prach` | `gnb`, `odu`, `-DENABLE_DFT_GPU=ON` | `-gpu-prach` DU, gNB |
| `build-gpu-fh` | `gnb`, `odu`, `-DENABLE_GPU_FRONTHAUL=ON` | `-gpu-inline` DU, gNB |
| `build-gpu-fapi-prach` | `odu_low`, `-DENABLE_DFT_GPU=ON` | `-gpu-prach` L1 |
| `build-gpu-fapi-fh` | `odu_low`, `-DENABLE_GPU_FRONTHAUL=ON` | `-gpu-inline` L1 |

Every run enables rfsim, ZeroMQ, UHD and DPDK, and builds with `-DASSERT_LEVEL=MINIMAL` and `MARCH=x86-64-v4`.
`build.py gen` then writes the `Dockerfile`: `Dockerfile.base` plus one final stage per image. Each final stage copies
in its binary, sets its file capabilities, checks its libraries and sets the image's default config.

| File | What it does |
|---|---|
| `Dockerfile.base` | the shared stages: source, dependencies, UHD, DPDK (and DPDK with its CUDA driver), the six compile runs, the CPU and GPU run-time bases |
| `build.py` | the image table (name, compile run, base, binary, default config); `gen`, `builder`, `build`, `check`, `push`, `clean` |
| `ocudu-build.sh` | one compile run: cmake, make, checks that every radio driver and DPDK made it in, `--version` |
| `runtime-setup.sh` | the run-time packages and library paths of every image |
| `tossi-ran-finish` | the last step of each image: file capabilities, library check, default config |

## Building

You need an x86-64 host with docker (buildx) and internet access. Then:

1. Put OCUDU-RAN (branch `dev_26_10`) next to this folder as `../TOSSI-RAN`, or set `SOURCE`. Only the commit set
   as `OCUDU_RAN_REF` in `Dockerfile.base` is built.
2. The GPU builds need NVIDIA MathDx 26.03 (cuFFTDx) in `third_party/nvidia-mathdx-26.03.0-cuda13/`. Download it from
   NVIDIA (developer account); its licence does not allow shipping it here.
3. Run:

```sh
python3 build.py gen
BUILD_CPUS=24-47 BUILD_MEMORY=60g python3 build.py builder   # the limits are optional
python3 build.py build          # all 28, about 1.5 h on 20 cores; or name some images
python3 build.py check          # starts each CPU image's binary with --version
docker login -u <account> && REGISTRY=<account> python3 build.py push
python3 build.py clean          # deletes the local images and the builder's cache
```

Build fixes this needs on `dev_26_10`:

- **FAPI split:** the prebuilt `include/ocudu/xsm/libxsm.so` links against libhugetlbfs. The FAPI stages install
  `libhugetlbfs-dev`, and every image installs `libhugetlbfs0`.
- **DPDK 25.11's `gpu/cuda` driver:** it does not compile with CUDA 13's headers (the unversioned `PFN_cu*` types are
  gone). It is built against CUDA 12.9's driver headers. It loads `libcuda` at run time, and a CUDA 13 driver serves
  the CUDA 12 API.
