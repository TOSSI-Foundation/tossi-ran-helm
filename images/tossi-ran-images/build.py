#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
"""Build, check, push and clean the 28 TOSSI-RAN images (the image sheet's 20 CPU images + 8 GPU ones).

Run on the build host as root (docker needs it), from this folder:
    python3 build.py gen                 write Dockerfile: Dockerfile.base + one final stage per image
    python3 build.py builder             create the buildx builder (BUILD_CPUS / BUILD_MEMORY hold it to part of the host)
    python3 build.py build [image ...]   build into the local docker (default: all 28, in compile-run order)
    python3 build.py check [image ...]   start each image's binary with --version, read its labels
    python3 build.py push [image ...]    push to Docker Hub as REGISTRY/<sheet name> (after `docker login`)
The dApp images (tossi-ran-*-dapp, tossi-dapp-refs, tossi-dapp-e3bridge) are built only when named, from DAPP_SOURCE
(TOSSI-RAN dapp_class_bc) and DAPP_SDK, tagged DAPP_TAG.
    python3 build.py clean               delete the 28 local images and the builder with its cache
"""
import os
import subprocess
import sys
import time
from pathlib import Path

REGISTRY = os.environ.get("REGISTRY", "adityagairola23")
SOURCE = os.environ.get("SOURCE", "../TOSSI-RAN")  # the OCUDU-RAN git repository (branch dev_26_10)
# the dApp images: the TOSSI-RAN dApp repository (branch dapp_class_bc) and the OCUDU dApp SDK; their images carry the
# tag DAPP_TAG (the dApp ref), never latest
# (a git worktree such as TOSSI-RAN-dapp cannot be a build context: its .git points outside it; give its main repository)
DAPP_SOURCE = os.environ.get("DAPP_SOURCE", SOURCE)
DAPP_SDK = os.environ.get("DAPP_SDK", "../ocudu-dapp-sdk")
DAPP_TAG = os.environ.get("DAPP_TAG", "910c70d")
BUILDER = "tossi-ran"
# On a host that runs other work, hold the build to some cores and memory, e.g. BUILD_CPUS=24-47 BUILD_MEMORY=60g;
# empty: no limit. NUM_JOBS (the Dockerfile's build arg, 20) should not exceed the cores given.
CPUS = os.environ.get("BUILD_CPUS", "")
MEMORY = os.environ.get("BUILD_MEMORY", "")

# name (as in the sheet), compile run, runtime, binary, example config made the default (None: mount your own)
IMAGES = [
    ("tossi-ran-cu", "build-cpu", "runtime-cpu", "ocu", "cu.yml"),
    ("tossi-ran-commercial-du", "build-cpu", "runtime-cpu", "odu", None),
    ("tossi-ran-commercial-du-acc100", "build-cpu", "runtime-cpu", "odu", None),
    ("tossi-ran-sdr-du", "build-cpu", "runtime-cpu", "odu", "du_rf_b200_tdd_n78_20mhz.yml"),
    ("tossi-ran-rfsim-du", "build-cpu", "runtime-cpu", "odu", None),
    ("tossi-ran-rfsim-du-sionna", "build-cpu", "runtime-cpu", "odu", "du_sionna_rfsim_n78_40mhz.yaml"),
    ("tossi-ran-commercial-mono", "build-cpu", "runtime-cpu", "gnb", "gnb_ru_ran550_tdd_n78_100mhz_4x2.yml"),
    ("tossi-ran-commercial-mono-acc100", "build-cpu", "runtime-cpu", "gnb", None),
    ("tossi-ran-sdr-mono", "build-cpu", "runtime-cpu", "gnb", "gnb_rf_b200_tdd_n78_20mhz.yml"),
    ("tossi-ran-rfsim-mono", "build-cpu", "runtime-cpu", "gnb", "gnb_rfsim.yaml"),
    ("tossi-ran-rfsim-mono-sionna", "build-cpu", "runtime-cpu", "gnb", "gnb_sionna_rfsim.yaml"),
    ("tossi-ran-commercial-du-fapi", "build-cpu-fapi", "runtime-cpu", "odu_high", None),
    ("tossi-ran-sdr-du-fapi", "build-cpu-fapi", "runtime-cpu", "odu_high", None),
    ("tossi-ran-rfsim-du-fapi", "build-cpu-fapi", "runtime-cpu", "odu_high", None),
    ("tossi-ran-commercial-l1-fapi", "build-cpu-fapi", "runtime-cpu", "odu_low", None),
    ("tossi-ran-commercial-l1-fapi-acc100", "build-cpu-fapi", "runtime-cpu", "odu_low", None),
    ("tossi-ran-sdr-l1-fapi", "build-cpu-fapi", "runtime-cpu", "odu_low", None),
    ("tossi-ran-sdr-l1-fapi-acc100", "build-cpu-fapi", "runtime-cpu", "odu_low", None),
    ("tossi-ran-rfsim-l1-fapi", "build-cpu-fapi", "runtime-cpu", "odu_low", None),
    ("tossi-ran-rfsim-l1-fapi-acc100", "build-cpu-fapi", "runtime-cpu", "odu_low", None),
    # GPU PRACH and GPU uplink fronthaul are separate images (RAN team, 11-02); fronthaul only for split 7.2
    ("tossi-ran-commercial-du-gpu-prach", "build-gpu-prach", "runtime-gpu", "odu", None),
    ("tossi-ran-commercial-du-gpu-inline", "build-gpu-fh", "runtime-gpu", "odu", None),
    ("tossi-ran-commercial-mono-gpu-prach", "build-gpu-prach", "runtime-gpu", "gnb", None),
    ("tossi-ran-commercial-mono-gpu-inline", "build-gpu-fh", "runtime-gpu", "gnb", "gpu_inline_acc_gnb.yml"),
    ("tossi-ran-commercial-l1-fapi-gpu-prach", "build-gpu-fapi-prach", "runtime-gpu", "odu_low", None),
    ("tossi-ran-commercial-l1-fapi-gpu-inline", "build-gpu-fapi-fh", "runtime-gpu", "odu_low", None),
    ("tossi-ran-sdr-l1-fapi-gpu-prach", "build-gpu-fapi-prach", "runtime-gpu", "odu_low", None),
    ("tossi-ran-rfsim-l1-fapi-gpu-prach", "build-gpu-fapi-prach", "runtime-gpu", "odu_low", None),
]
# the dApp images (image.variant dapp of the charts): the DU or gNB with the dApp runtime and its tools
DAPP_IMAGES = [
    ("tossi-ran-commercial-du-dapp", "odu", None),
    ("tossi-ran-sdr-du-dapp", "odu", "du_rf_b200_tdd_n78_20mhz.yml"),
    ("tossi-ran-rfsim-du-dapp", "odu", None),
    ("tossi-ran-commercial-mono-dapp", "gnb", None),
    ("tossi-ran-sdr-mono-dapp", "gnb", "gnb_rf_b200_tdd_n78_20mhz.yml"),
    ("tossi-ran-rfsim-mono-dapp", "gnb", "gnb_rfsim.yaml"),
]
DAPP_EXTRA = ["tossi-dapp-refs", "tossi-dapp-e3bridge"]  # stages of Dockerfile.base itself
DAPP = [i[0] for i in DAPP_IMAGES] + DAPP_EXTRA
BY_NAME = {i[0]: i for i in IMAGES}
HERE = Path(__file__).resolve().parent


def run(*cmd, check=True):
    print("+", " ".join(cmd), flush=True)
    return subprocess.run(cmd, check=check)


def stage(name, build, runtime, binary, config):
    finish = f"tossi-ran-finish {binary}" + (f" {config}" if config else "")
    return f"""
FROM {runtime} AS {name}
COPY --from={build} /opt/tossi-ran/bin/{binary} /usr/local/bin/{binary}
RUN {finish}
LABEL org.opencontainers.image.title="{name}"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/{binary}"]
CMD ["-c", "/etc/tossi-ran/config.yml"]
"""


def dapp_stage(name, binary, config):
    finish = f"tossi-ran-finish {binary}" + (f" {config}" if config else "")
    # the catalog dir root-owned and not group/other-writable, as the dApp runtime admits only such files; the chart
    # fills it from an init container. The dApp configs (configs/dapp_rfsim) beside the image's configs
    return f"""
FROM runtime-cpu AS {name}
ARG OCUDU_RAN_DAPP_BRANCH
ARG OCUDU_RAN_DAPP_REF
COPY --from=build-cpu-dapp /opt/tossi-ran/bin/{binary} /usr/local/bin/{binary}
COPY --from=build-cpu-dapp /opt/tossi-ran/bin/ocudu-dappctl /opt/tossi-ran/bin/ocudu-dapp-preflight /opt/tossi-ran/bin/ocudu-dapp-package /usr/local/bin/
COPY --from=source-dapp /src/configs/dapp_rfsim/ /etc/tossi-ran/configs/dapp_rfsim/
RUN {finish} && install -d -o root -g root -m 0755 /opt/ocudu/dapps && \
    ! ldd /usr/local/bin/ocudu-dappctl /usr/local/bin/ocudu-dapp-preflight /usr/local/bin/ocudu-dapp-package | grep "not found"
LABEL org.opencontainers.image.title="{name}" org.opencontainers.image.ref.name="${{OCUDU_RAN_DAPP_BRANCH}}" \
      org.opencontainers.image.revision="${{OCUDU_RAN_DAPP_REF}}"
USER 1000
ENTRYPOINT ["catatonit", "--", "/usr/local/bin/{binary}"]
CMD ["-c", "/etc/tossi-ran/config.yml"]
"""


def gen():
    out = (HERE / "Dockerfile.base").read_text()
    out += "\n# ---- the images, named as in the TOSSI-RAN image sheet (generated by build.py gen)\n"
    out += "".join(stage(*i) for i in IMAGES)
    out += "\n# ---- the dApp images (generated by build.py gen)\n"
    out += "".join(dapp_stage(*i) for i in DAPP_IMAGES)
    (HERE / "Dockerfile").write_text(out)
    print(f"Dockerfile: {len(IMAGES)} images")


def pick(names):
    for n in names:
        if n not in BY_NAME and n not in DAPP:
            sys.exit(f"{n} is not one of the sheet's images or the dApp images ({' '.join(DAPP)})")
    return names or [i[0] for i in IMAGES]


def ref(n):
    """The image's name and tag: the dApp images carry DAPP_TAG, the sheet's images latest."""
    return f"{REGISTRY}/{n}:{DAPP_TAG}" if n in DAPP else f"{REGISTRY}/{n}"


def builder():
    have = subprocess.run(["docker", "buildx", "inspect", BUILDER], capture_output=True).returncode == 0
    if not have:
        limits = [o for k, v in (("cpuset-cpus", CPUS), ("memory", MEMORY)) if v for o in ("--driver-opt", f"{k}={v}")]
        run("docker", "buildx", "create", "--name", BUILDER, "--driver", "docker-container", *limits)
    run("docker", "buildx", "inspect", "--bootstrap", BUILDER)


def build(names):
    failed = []
    for n in pick(names):
        t = time.time()
        dapp = ["--build-context", f"ocudu-ran-dapp={DAPP_SOURCE}", "--build-context", f"dapp-sdk={DAPP_SDK}"] if n in DAPP else []
        jobs = ["--build-arg", f"NUM_JOBS={os.environ['NUM_JOBS']}"] if os.environ.get("NUM_JOBS") else []
        r = run("docker", "buildx", "build", "--builder", BUILDER, "--progress", "plain",
                "--build-context", f"ocudu-ran={SOURCE}", *dapp, *jobs, "--target", n, "-t", ref(n), "--load", ".",
                check=False)
        print(f"== {'built' if r.returncode == 0 else 'FAILED'} {ref(n)} in {(time.time() - t) / 60:.1f} min", flush=True)
        if r.returncode:
            failed.append(n)  # go on: an image of another compile run may still build
    print(f"== {len(pick(names)) - len(failed)} built, {len(failed)} failed: {' '.join(failed)}", flush=True)
    sys.exit(1 if failed else 0)


def check(names):
    for n in pick(names):
        if n in DAPP_EXTRA:
            continue
        _, _, runtime, binary, _ = BY_NAME[n] if n in BY_NAME else (n, None, "runtime-cpu", dict((i[0], i[1]) for i in DAPP_IMAGES)[n], None)
        img = ref(n)
        rev = subprocess.run(["docker", "inspect", "-f", '{{index .Config.Labels "org.opencontainers.image.revision"}}', img],
                             capture_output=True, text=True).stdout.strip()
        if runtime == "runtime-gpu":  # needs a host NVIDIA driver to start; its libraries were checked in the build
            print(f"== {img}: revision {rev[:10]}, GPU image (not started here)")
            continue
        # the binary's file capabilities must be in the container's bounding set, as the charts' securityContext does
        caps = ["--cap-add", "SYS_NICE", "--cap-add", "IPC_LOCK", "--cap-add", "PERFMON"]
        r = subprocess.run(["docker", "run", "--rm", *caps, img, "--version"], capture_output=True, text=True)
        ok = r.returncode == 0
        print(f"== {img}: revision {rev[:10]}, {binary} --version {'OK' if ok else 'FAILED'}: {(r.stdout + r.stderr).strip()[:120]}")
        if not ok:
            sys.exit(1)


def push(names):
    for n in pick(names):
        run("docker", "push", ref(n))


def clean():
    for n in pick([]):
        run("docker", "image", "rm", f"{REGISTRY}/{n}", check=False)
    run("docker", "buildx", "rm", BUILDER, check=False)  # removes the builder and its build cache


if __name__ == "__main__":
    cmd, args = (sys.argv[1], sys.argv[2:]) if len(sys.argv) > 1 else ("help", [])
    {"gen": lambda: gen(), "builder": lambda: builder(), "build": lambda: build(args), "check": lambda: check(args),
     "push": lambda: push(args), "clean": lambda: clean()}.get(cmd, lambda: print(__doc__))()
