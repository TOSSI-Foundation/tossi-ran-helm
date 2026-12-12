#!/bin/bash
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
#
# aerial-host.sh: NVIDIA Aerial (CUDA-Accelerated RAN) on this server for the Aerial FAPI split, installed with Aerial's
# own installer (cubb_scripts/install: its Makefile, scripts and .stamps), and only what is missing. Runs on the host as
# root; agent/aerial/ensure.sh puts it there and runs it from a pod in the host's namespaces.
#
#   aerial-host.sh status   "ready", or what is missing (one line each). Changes nothing.
#   aerial-host.sh start    ready: says so. Otherwise starts `ensure` as the systemd unit tossi-aerial (a reboot does not
#                           stop it: the unit is enabled until it ends) unless it already runs.
#   aerial-host.sh ensure   each step only when its check fails, in Aerial's order:
#     tree      AERIAL_DIR holds the Aerial tree (an existing one is used as it is, wherever it is; else cloned at AERIAL_REF)
#     kernel    `make prepare` (Aerial's kernel, isolcpus) and a reboot, when the running kernel is not Aerial's
#     drivers   `make install` (DOCA/OFED, GPU driver, Docker, aerial0x names, PTP and system services), answering its
#               prompts (fed `yes`). Its drivers step runs install_aerial_kernel.sh --remove-other-kernels: by then
#               Aerial's kernel has booted.
#     build     `make build_aerial` (quickstart-aerial.sh: the SDK built in the NGC container), PROFILE as asked
#     runtime   the NVIDIA runtime in the cluster's containerd (nvidia-ctk), for the pod's runtimeClassName nvidia
#     image     the L1 image (and IMPORT's images, built here and not pushed) in the cluster's containerd (k8s.io)
#   A server where all checks pass (Aerial installed earlier, by this or by hand) is left as it is.
#
# State in /var/lib/tossi/aerial: state (running | reboot | ready | failed: <why>), log (this and Aerial's output),
# env (the settings ensure.sh gave), sdk (a link to the tree: the L1 pod mounts it as /opt/nvidia/cuBB).
set -uo pipefail
S=/var/lib/tossi/aerial
mkdir -p "$S"
[ -f "$S/env" ] && . "$S/env"
AERIAL_REPO=${AERIAL_REPO:-https://github.com/NVIDIA/aerial-cuda-accelerated-ran.git}
AERIAL_REF=${AERIAL_REF:-29f5870}                 # Release 26-1 and NVIDIA's -cubb image tag fix (the tree run on a Spark before)
AERIAL_TAG=${AERIAL_TAG:-26-1-cubb}               # its NGC container (nvidia_aerial_installation's TAG)
PROFILE=${PROFILE:-oai.conf}                      # quickstart-aerial.sh's default: FAPI 10.02 (the docs' tested build)
ISOLCPUS=${ISOLCPUS:-}                            # empty: Aerial's default for the platform (versions.sh: 4-19 on a Spark)
IMPORT=${IMPORT:-}                                # more images for the cluster from this server's docker (space separated)
FH_NIC=${FH_NIC:-}                                # the fronthaul port's PCI address: PTP goes there when Aerial sees no PTP
L1_IMAGE=nvcr.io/nvidia/aerial/aerial-cuda-accelerated-ran:$AERIAL_TAG
# every Aerial step gets the image's tag: Aerial 26-1's versions.sh defaults to 26-1, a tag NGC does not have (only
# 26-1-cubb, its container scripts' default), and its drivers step fails on that image check (live 2026-12-12)
export AERIAL_VERSION_TAG=$AERIAL_TAG
export HOME=/root DEBIAN_FRONTEND=noninteractive

say() { echo "$*" > "$S/state"; echo "aerial-host: $*"; }

# the tree: AERIAL_DIR, else one already on this server (quickstart-aerial.sh links ~/aerial-cuda-accelerated-ran to it)
tree() {
    local d
    for d in "${AERIAL_DIR:-}" "$(readlink -f "$S/sdk" 2>/dev/null)" /root/aerial-cuda-accelerated-ran \
             /home/*/aerial-cuda-accelerated-ran /opt/aerial-cuda-accelerated-ran; do
        [ -n "$d" ] && [ -f "$d/cubb_scripts/install/Makefile" ] && { readlink -f "$d"; return; }
    done
    echo "${AERIAL_DIR:-/opt/aerial-cuda-accelerated-ran}"
}
D=$(tree)
I=$D/cubb_scripts/install

# Aerial's versions.sh is written for a shell without set -u (it reads unset variables): sourced with -u it stops early
versions() { (set +u; . "$I/versions.sh" >/dev/null 2>&1; echo "${KERNEL_VERSION:-?} ${GPU_DRIVER_VERSION:-?} ${DOCKER_VERSION:-?}"); }
built() { ls "$D"/build.*/cuPHY-CP/cuphycontroller/examples/cuphycontroller_scf "$D"/build/cuPHY-CP/cuphycontroller/examples/cuphycontroller_scf 2>/dev/null | head -1; }
# the fronthaul port's name (aerial0x once Aerial's net step ran) and whether /etc/ptp.conf is on it
fh_if() { [ -n "$FH_NIC" ] && ls "/sys/bus/pci/devices/$FH_NIC/net/" 2>/dev/null | head -1; }
ptp_on_fh() { local f; f=$(fh_if); [ -z "$f" ] || grep -qxF "[$f]" /etc/ptp.conf 2>/dev/null; }
k8s_has() { command -v ctr >/dev/null && ctr -n k8s.io images ls -q 2>/dev/null | grep -qxF "$1"; }

# Aerial's kernel step refuses a server with Secure Boot on (its kernel and GPU driver modules are unsigned)
secureboot() { mokutil --sb-state 2>/dev/null | grep -qi 'SecureBoot enabled'; }

missing() {
    secureboot && echo "firmware: Secure Boot is on: turn it off in the server's UEFI setup (Aerial's kernel and GPU driver need it off)"
    [ -f "$I/Makefile" ] || { echo "tree: no Aerial tree in $D"; return; }
    read -r kv gv dv < <(versions)
    [ "$(uname -r)" = "$kv" ] || echo "kernel: running $(uname -r), Aerial wants $kv"
    local g; g=$(cat /sys/module/nvidia/version 2>/dev/null || echo none)
    [ "$g" = "$gv" ] || echo "drivers: GPU driver $g, Aerial wants $gv"
    # Docker, the container toolkit and DOCA (mst) installed, any version: a newer Docker than Aerial's is not
    # downgraded on a server that runs (it is the cluster's containerd too)
    command -v docker >/dev/null || echo "drivers: no Docker, Aerial wants $dv"
    command -v nvidia-ctk >/dev/null || echo "drivers: no NVIDIA container toolkit"
    command -v mst >/dev/null || echo "drivers: no DOCA/MFT (mst)"
    local u; for u in ptp4l phc2sys nvidia cpu-latency; do
        systemctl is-active -q "$u" || echo "drivers: service $u not running"
    done
    ptp_on_fh || echo "ptp: /etc/ptp.conf is not on the fronthaul port $(fh_if) ($FH_NIC)"
    [ -n "$(built)" ] || echo "build: no cuphycontroller_scf built in $D"
    if command -v ctr >/dev/null && systemctl is-active -q kubelet; then
        containerd config dump 2>/dev/null | grep -q 'runtimes.nvidia\]' || echo "runtime: no nvidia runtime in containerd (the L1 pod's runtimeClassName nvidia)"
        local i; for i in "$L1_IMAGE" $IMPORT; do k8s_has "docker.io/${i#docker.io/}" || k8s_has "$i" || echo "image: $i not in the cluster's containerd"; done
    fi
}

status() { local m; m=$(missing); [ -z "$m" ] && echo ready || echo "$m"; }

finish() {   # the unit's last word: it does not run again at the next boot
    rm -f /etc/apt/apt.conf.d/99tossi-aerial
    systemctl disable -q tossi-aerial 2>/dev/null || true
    say "$1"
    [ "$1" = ready ] || exit 1
    exit 0
}

ensure() {
    exec >> "$S/log" 2>&1
    echo "==== $(date -Is) ensure in $D (PROFILE=$PROFILE ISOLCPUS=${ISOLCPUS:-Aerial default})"
    say running
    secureboot && finish "failed: Secure Boot is on: turn it off in the server's UEFI setup, then deploy again (Aerial's kernel and GPU driver need it off)"
    # Aerial's apt steps beside a running cluster: config files kubeadm changed stay as they are (Docker's
    # containerd.io is the cluster's runtime: its package's config.toml turns the CRI plugin off)
    printf 'Dpkg::Options {"--force-confdef";"--force-confold";};\n' > /etc/apt/apt.conf.d/99tossi-aerial

    if [ ! -f "$I/Makefile" ]; then
        echo "-- tree: cloning $AERIAL_REPO at $AERIAL_REF into $D"
        command -v git-lfs >/dev/null || apt-get install -y -q git git-lfs make tmux || finish "failed: apt could not install git-lfs"
        git clone --recurse-submodules "$AERIAL_REPO" "$D" && git -C "$D" checkout -q "$AERIAL_REF" &&
            git -C "$D" submodule update --init --recursive && git -C "$D" lfs pull || finish "failed: the Aerial clone"
        I=$D/cubb_scripts/install
    fi
    ln -sfn "$D" "$S/sdk"
    read -r kv gv dv < <(versions)
    command -v make >/dev/null || apt-get install -y -q build-essential || finish "failed: apt could not install make"

    if [ "$(uname -r)" != "$kv" ]; then
        if [ -d "/lib/modules/$kv" ] && [ -f "$I/.stamps/kernel" ] && [ -f "$S/rebooted" ]; then
            finish "failed: rebooted once but the running kernel is $(uname -r), not $kv (check GRUB's default entry)"
        fi
        echo "-- kernel: make prepare"
        make -C "$I" prepare ${ISOLCPUS:+ISOLCPUS=$ISOLCPUS} < <(yes) || finish "failed: make prepare (see $S/log)"
        say "reboot"
        touch "$S/rebooted"
        systemctl enable -q tossi-aerial
        echo "-- reboot into $kv"
        systemctl reboot
        exit 0
    fi
    rm -f "$S/rebooted"

    # NVIDIA's testbed guide: `make all && sudo reboot`, then `make all` again (it goes on from its stamps): the drivers
    # (OFED, GPU driver, NIC firmware) take effect at the reboot. So: make install, one reboot, make install again
    if missing | grep -q '^drivers:' || [ -f "$S/rebooted-drivers" ]; then
        echo "-- drivers: make install"
        make -C "$I" install < <(yes) || finish "failed: make install (see $S/log)"
        if [ ! -f "$S/rebooted-drivers" ]; then
            touch "$S/rebooted-drivers"; say reboot; systemctl enable -q tossi-aerial
            echo "-- reboot: Aerial's drivers take effect at a reboot; make install runs again after it"
            systemctl reboot; exit 0
        fi
        [ "$(cat /sys/module/nvidia/version 2>/dev/null)" = "$gv" ] || finish "failed: the GPU driver is not $gv after a reboot"
    fi
    rm -f "$S/rebooted-drivers"

    # Aerial's services step puts PTP on the first aerial0x port that has PTP traffic, else on aerial00; with no PTP
    # seen (grandmaster not sending yet) and the fronthaul on another port, its own script again with --interface
    if ! ptp_on_fh; then
        echo "-- ptp: install_services.sh --interface=$(fh_if) (Aerial saw no PTP; the fronthaul port is $FH_NIC)"
        (cd "$I" && ./install_services.sh --interface="$(fh_if)") || finish "failed: install_services.sh --interface=$(fh_if) (see $S/log)"
    fi

    if [ -z "$(built)" ]; then
        echo "-- build: make build_aerial PROFILE=$PROFILE"
        make -C "$I" build_aerial PROFILE="$PROFILE" AERIAL_VERSION_TAG="$AERIAL_TAG" < <(yes) || finish "failed: make build_aerial (see $S/log)"
        [ -n "$(built)" ] || finish "failed: make build_aerial ended without cuphycontroller_scf"
    fi

    if command -v ctr >/dev/null && systemctl is-active -q kubelet; then
        if missing | grep -q '^runtime:'; then
            echo "-- runtime: nvidia-ctk runtime configure --runtime=containerd (running containers keep running)"
            nvidia-ctk runtime configure --runtime=containerd && systemctl restart containerd || finish "failed: the nvidia runtime in containerd"
            sleep 5
        fi
        local i
        for i in "$L1_IMAGE" $IMPORT; do
            k8s_has "docker.io/${i#docker.io/}" || k8s_has "$i" && continue
            echo "-- image: $i into the cluster's containerd"
            docker image inspect "$i" >/dev/null 2>&1 || docker pull "$i" || finish "failed: no image $i on this server"
            docker save "$i" | ctr -n k8s.io images import - || finish "failed: importing $i into containerd"
        done
    fi

    local m; m=$(missing)
    [ -z "$m" ] || finish "failed: still missing after the install: $(echo "$m" | tr '\n' ';')"
    finish ready
}

start() {
    local st; st=$(status)
    if [ "$st" = ready ]; then say ready; ln -sfn "$D" "$S/sdk"; return; fi
    if systemctl is-active -q tossi-aerial; then echo "aerial-host: the install runs already ($(cat "$S/state"))"; return; fi
    echo "$st" | sed 's/^/aerial-host: missing: /'
    cat > /etc/systemd/system/tossi-aerial.service <<EOF
[Unit]
Description=TOSSI: NVIDIA Aerial installed for the Aerial FAPI split (agent/aerial/aerial-host.sh)
After=network-online.target docker.service
Wants=network-online.target

[Service]
Type=simple
ExecStart=/bin/bash $S/aerial-host.sh ensure
TimeoutStartSec=0

[Install]
WantedBy=multi-user.target
EOF
    systemctl daemon-reload
    say running
    systemctl start --no-block tossi-aerial
}

case "${1:-status}" in
    status) status ;;
    start) start ;;
    ensure) ensure ;;
    *) echo "usage: $0 status|start|ensure" >&2; exit 2 ;;
esac
