#!/bin/bash

# SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

# This script runs the TOSSI RAN DU (odu) binary with the provided configuration file.
# - Prepends the F1 bind address (BIND_ADDR, else POD_IP) as f1ap.bind_addrs and
#   f1u.socket[].bind_addr, unless the config binds F1 itself. F1AP advertises it to the CU,
#   which sends F1-U there.
# - If a hal section exists with eal_args, replaces the CPU core list inside @(...)
#   with the CPUs available to the container as read from cgroups (v1/v2).
# - expert_execution.affinities *_cpus lists outside those CPUs (another server's numbers) become the container's CPUs.
# - When HOSTNETWORK=false and an SR-IOV VF is allocated (RESOURCE_EXTENDED):
#     ru_ofh + hal present  -> DPDK: replaces network_interface with BDF and du_mac_addr
#     ru_ofh + no hal       -> fatal error (SR-IOV without DPDK config)
#     no ru_ofh             -> SR-IOV replacement skipped silently
#   When HOSTNETWORK=true, network_interface is set by the user in the config directly.
# - If PRESERVE_OLD_LOGS=true, log file paths are updated with a timestamp and a
#   'current' symlink is created for easy navigation.
# - The runtime config is written to ${TOSSI_RAN_WORK_DIR} (falling back to ${TOSSI_RAN_LOG_DIR}),
#   keeping the log volume free of mutable runtime state.
# - The rendered config is snapshotted to ${TOSSI_RAN_LOG_DIR}/du-config-rendered.yml.
# - The binary is restarted automatically on clean exit.
# - SIGTERM/SIGINT are forwarded gracefully to the odu process.
#
# Usage: ./entrypoint.sh /etc/config/du-config.yml

#==============================================================================
# Logging Functions
#==============================================================================

readonly LOG_INFO="INFO"
readonly LOG_WARN="WARN"
readonly LOG_ERROR="ERROR"
readonly LOG_FATAL="FATAL"

log_info() {
    echo "[$(date +'%Y-%m-%d %H:%M:%S')] [${LOG_INFO}] $*"
}

log_warn() {
    echo "[$(date +'%Y-%m-%d %H:%M:%S')] [${LOG_WARN}] $*" >&2
}

log_error() {
    echo "[$(date +'%Y-%m-%d %H:%M:%S')] [${LOG_ERROR}] $*" >&2
}

log_fatal() {
    echo "[$(date +'%Y-%m-%d %H:%M:%S')] [${LOG_FATAL}] $*" >&2
    exit 1
}

#==============================================================================
# Validation Functions
#==============================================================================

validate_config_file() {
    local config_file="$1"

    if [ -z "$config_file" ]; then
        log_error "Config file path not provided"
        return 1
    fi

    if [ ! -f "$config_file" ]; then
        log_error "Config file not found: $config_file"
        return 1
    fi

    if [ ! -r "$config_file" ]; then
        log_error "Config file not readable: $config_file"
        return 1
    fi

    log_info "Config file validated: $config_file"
    return 0
}

#==============================================================================
# Configuration Manipulation Functions
#==============================================================================

# Update log file paths with timestamps
update_config_paths() {
    local config_file="$1"

    if [ -z "$config_file" ]; then
        log_error "update_config_paths: Config file not provided"
        return 1
    fi

    if [ ! -f "$config_file" ]; then
        log_error "update_config_paths: Config file not found: $config_file"
        return 1
    fi

    local timestamp
    timestamp=$(date +'%Y%m%d-%H%M%S')

    # Only a value with a directory part names a log directory: "stdout",
    # "stderr" or a bare file name would make dirname return "." and the
    # timestamped directory would be created in the working directory.
    local first_line
    first_line=$(grep -E '^[[:space:]]*[A-Za-z0-9_]*filename:[[:space:]]*[^[:space:]]*/' "$config_file" | head -1)
    if [ -z "$first_line" ]; then
        log_info "No filename entry with a directory in config, skipping log path update" >&2
        return 0
    fi

    local original_path
    original_path=$(echo "$first_line" | sed -E 's/^[[:space:]]*[A-Za-z0-9_]*filename:[[:space:]]*(.*)$/\1/')

    local current_dir
    current_dir=$(dirname "$original_path")

    local ts_candidate base_dir
    ts_candidate=$(basename "$current_dir")
    if [[ "$ts_candidate" =~ ^[0-9]{8}-[0-9]{6}$ ]]; then
        base_dir=$(dirname "$current_dir")
    else
        base_dir="$current_dir"
    fi

    local new_folder="${base_dir}/${timestamp}"

    if ! mkdir -p "$new_folder"; then
        log_error "Failed to create log directory: $new_folder"
        return 1
    fi

    log_info "Created log directory: $new_folder" >&2

    if ! sed -i -E "s#([[:space:]]*(filename|[A-Za-z0-9_]+_filename):[[:space:]])${base_dir}(/[0-9]{8}-[0-9]{6})?/#\1${base_dir}/${timestamp}/#g" "$config_file"; then
        log_error "Failed to update log paths in config"
        return 1
    fi

    # Create current symlink
    local symlink_path="${base_dir}/current"
    if [ -L "$symlink_path" ]; then
        rm -f "$symlink_path"
    fi

    if ! ln -sf "./${timestamp}" "${symlink_path}"; then
        log_warn "Failed to create symlink: $symlink_path"
    fi

    echo "$new_folder"
    return 0
}

#==============================================================================
# Hardware Detection Functions
#==============================================================================

# Detect container-available CPUs from cgroups (v1/v2, privileged/non-privileged)
get_container_cpus() {
    local cpuset=""
    local cgroup_path=""

    if [ -f /proc/self/cgroup ]; then
        cgroup_path=$(grep -E "cpuset|0::" /proc/self/cgroup | head -1 | cut -d: -f3)
    fi

    if [ -n "$cgroup_path" ] && [ "$cgroup_path" != "/" ]; then
        if [ -f "/sys/fs/cgroup${cgroup_path}/cpuset.cpus.effective" ]; then
            cpuset=$(cat "/sys/fs/cgroup${cgroup_path}/cpuset.cpus.effective")
        elif [ -f "/sys/fs/cgroup/cpuset${cgroup_path}/cpuset.cpus" ]; then
            cpuset=$(cat "/sys/fs/cgroup/cpuset${cgroup_path}/cpuset.cpus")
        elif [ -f "/sys/fs/cgroup${cgroup_path}/cpuset.cpus" ]; then
            cpuset=$(cat "/sys/fs/cgroup${cgroup_path}/cpuset.cpus")
        fi
    fi

    if [ -z "$cpuset" ]; then
        if [ -f /sys/fs/cgroup/cpuset.cpus.effective ]; then
            cpuset=$(cat /sys/fs/cgroup/cpuset.cpus.effective)
        elif [ -f /sys/fs/cgroup/cpuset/cpuset.cpus ]; then
            cpuset=$(cat /sys/fs/cgroup/cpuset/cpuset.cpus)
        elif [ -f /sys/fs/cgroup/cpuset.cpus ]; then
            cpuset=$(cat /sys/fs/cgroup/cpuset.cpus)
        fi
    fi

    if [ -z "$cpuset" ]; then
        log_error "Could not determine CPU set from cgroup; refusing unsafe DPDK CPU fallback"
        return 1
    fi

    echo "[$(date +'%Y-%m-%d %H:%M:%S')] [INFO] Detected CPU set from cgroup: $cpuset" >&2
    echo "$cpuset" | xargs
    return 0
}

count_cpuset_cpus() {
    local cpuset="$1"
    local item start end total=0
    local -a items

    IFS=',' read -r -a items <<< "$cpuset"
    for item in "${items[@]}"; do
        if [[ "$item" =~ ^([0-9]+)-([0-9]+)$ ]]; then
            start="${BASH_REMATCH[1]}"
            end="${BASH_REMATCH[2]}"
            [ "$end" -ge "$start" ] || return 1
            total=$((total + end - start + 1))
        elif [[ "$item" =~ ^[0-9]+$ ]]; then
            total=$((total + 1))
        else
            return 1
        fi
    done

    echo "$total"
}

# Update hal.eal_args cores (inside @(...)) only if hal section exists
update_hal_eal_args() {
    local config_file="$1"

    if [ -z "$config_file" ]; then
        log_error "update_hal_eal_args: Config file not provided"
        return 1
    fi

    if [ "${KEEP_EAL_CPUS:-false}" = "true" ]; then
        log_warn "radio.split7_2.keepEalCpus: keeping the CPUs in hal.eal_args as configured (no exclusive-CPU check)"
        return 0
    fi

    if ! grep -q "^[[:space:]]*hal:" "$config_file"; then
        log_info "No hal section found, skipping eal_args update"
        return 0
    fi

    if ! grep -q "^[[:space:]]*eal_args:" "$config_file"; then
        log_info "No eal_args found, skipping update"
        return 0
    fi

    if ! grep -Eq '^[[:space:]]*eal_args:.*(\([-0-9,]+\))?@\([-0-9,]+\)' "$config_file"; then
        log_error "hal.eal_args must contain a runtime-rewritable @(...) CPU mapping"
        return 1
    fi

    if ! [[ "${EXPECTED_CPUS:-}" =~ ^[1-9][0-9]*$ ]]; then
        log_error "DPDK requires an integer CPU request exposed as EXPECTED_CPUS"
        return 1
    fi

    local cpus actual_cpus
    if ! cpus=$(get_container_cpus); then
        return 1
    fi
    if ! actual_cpus=$(count_cpuset_cpus "$cpus"); then
        log_error "Invalid cgroup CPU set: $cpus"
        return 1
    fi
    if [ "$actual_cpus" -ne "$EXPECTED_CPUS" ]; then
        log_error "Cgroup CPU set '$cpus' has ${actual_cpus} CPUs; expected ${EXPECTED_CPUS} exclusive CPUs"
        return 1
    fi

    # Replace only the CPU list after @(...), preserving the lcore mapping before it.
    # Supports both formats: @(cpus) and (lcores)@(cpus)
    if ! sed -i -E "s/(\\([-0-9,]+\\))?@\\([-0-9,]+\\)/\\1@(${cpus})/" "$config_file"; then
        log_error "Failed to update hal.eal_args"
        return 1
    fi
    if ! grep -qF "@(${cpus})" "$config_file"; then
        log_error "hal.eal_args CPU mapping was not updated"
        return 1
    fi

    log_info "Updated hal.eal_args CPU list to: ${cpus}"
    return 0
}

# "1,3,5-7" -> "1 3 5 6 7"
expand_cpus() {
    local item lo hi out=""
    IFS=',' read -r -a _items <<< "$1"
    for item in "${_items[@]}"; do
        item=$(echo "$item" | xargs)
        [ -z "$item" ] && continue
        if [[ "$item" =~ ^([0-9]+)-([0-9]+)$ ]]; then
            lo=${BASH_REMATCH[1]}; hi=${BASH_REMATCH[2]}
            for ((c = lo; c <= hi; c++)); do out="$out $c"; done
        elif [[ "$item" =~ ^[0-9]+$ ]]; then
            out="$out $item"
        else
            return 1
        fi
    done
    echo "$out" | xargs
}

# Is every CPU of list $1 in list $2?
cpus_within() {
    local a b c
    a=$(expand_cpus "$1") || return 1
    b=" $(expand_cpus "$2") "
    for c in $a; do [[ "$b" == *" $c "* ]] || return 1; done
    return 0
}

# expert_execution.affinities: every *_cpus list (main_pool_cpus, ru_cpus, low_priority_cpus ...) the config names that is not
# within the CPUs this container got (another server's numbers, written into the site's values) becomes this container's
# CPUs. A list that fits is kept as it is. The binary refuses a CPU outside its set ("Invalid CPU core selected").
update_affinity_cpus() {
    local config_file="$1" cpus line key val
    grep -Eq '^[[:space:]]*[a-z_]+_cpus:[[:space:]]*["\x27]?[0-9]' "$config_file" || return 0
    # the CPUs this process may run on (what the binary checks: reserved and isolated CPUs are not in it, even when the
    # cgroup's cpuset names them), else the cgroup's
    cpus=$(sed -n 's/^Cpus_allowed_list:[[:space:]]*//p' /proc/self/status 2>/dev/null | xargs)
    if [ -z "$cpus" ] && ! cpus=$(get_container_cpus); then
        log_warn "affinities: the container's CPUs are not known; the configured CPU lists are kept"
        return 0
    fi
    log_info "affinities: this process may run on CPUs ${cpus}"
    while IFS= read -r line; do
        key=$(echo "$line" | sed -E 's/^[[:space:]]*([a-z_]+_cpus):.*/\1/')
        val=$(echo "$line" | sed -E 's/^[[:space:]]*[a-z_]+_cpus:[[:space:]]*//; s/[[:space:]]*(#.*)?$//; s/["\x27]//g')
        if cpus_within "$val" "$cpus"; then
            continue
        fi
        sed -i -E "s/^([[:space:]]*${key}:)[[:space:]]*.*$/\1 ${cpus}/" "$config_file"
        log_warn "affinities: ${key} named CPUs ${val}, not all of them this container's (${cpus}): ${key} is now ${cpus}"
    done < <(grep -E '^[[:space:]]*[a-z_]+_cpus:[[:space:]]*["\x27]?[0-9]' "$config_file")
    return 0
}

#==============================================================================
# SR-IOV Detection Functions
#==============================================================================

has_hal_section() {
    grep -q "^[[:space:]]*hal:" "$1"
}

has_hal_eal_args() {
    grep -q "^[[:space:]]*eal_args:" "$1"
}

has_ru_ofh_section() {
    grep -q "^[[:space:]]*ru_ofh:" "$1"
}

#==============================================================================
# Network Configuration Functions
#==============================================================================

# Get MAC address for a PCI BDF without requiring CAP_SYSLOG.
# Try order:
#   1. Direct sysfs net address  (VF still bound to kernel driver)
#   2. PF ip-link VF entry       (VF bound to vfio-pci / DPDK)
#   3. dmesg fallback            (last resort; may fail without CAP_SYSLOG)
get_mac_for_bdf() {
    local bdf="$1"
    local mac=""

    # 1. Direct sysfs — works when VF is bound to a kernel net driver
    local sysfs_net="/sys/bus/pci/devices/${bdf}/net"
    if [ -d "$sysfs_net" ]; then
        mac=$(cat "${sysfs_net}"/*/address 2>/dev/null | head -1)
    fi

    # 2. Via Physical Function — works for DPDK/vfio-pci bound VFs
    if [ -z "$mac" ]; then
        local physfn_link="/sys/bus/pci/devices/${bdf}/physfn"
        if [ -L "$physfn_link" ]; then
            local pf_bdf
            pf_bdf=$(basename "$(readlink -f "$physfn_link")")
            local pf_net="/sys/bus/pci/devices/${pf_bdf}/net"
            if [ -d "$pf_net" ]; then
                local pf_iface
                pf_iface=$(ls "$pf_net" 2>/dev/null | head -1)
                if [ -n "$pf_iface" ]; then
                    # Find this VF's index under the PF
                    local vf_idx=0
                    while [ -L "/sys/bus/pci/devices/${pf_bdf}/virtfn${vf_idx}" ]; do
                        local vf_bdf
                        vf_bdf=$(basename "$(readlink -f "/sys/bus/pci/devices/${pf_bdf}/virtfn${vf_idx}")")
                        if [ "$vf_bdf" = "$bdf" ]; then
                            mac=$(ip link show "$pf_iface" 2>/dev/null \
                                | grep "vf ${vf_idx} " \
                                | sed -n 's/.*link\/ether \([0-9a-fA-F:]\+\).*/\1/p')
                            break
                        fi
                        vf_idx=$((vf_idx + 1))
                    done
                fi
            fi
        fi
    fi

    # 3. dmesg fallback (requires CAP_SYSLOG on kernels >= 5.8; may fail in restricted containers)
    if [ -z "$mac" ]; then
        mac=$(dmesg 2>/dev/null | grep "$bdf" | grep "MAC address:" | tail -n 1 \
            | sed -n 's/.*MAC address: \([0-9a-fA-F:]\+\).*/\1/p')
    fi

    echo "$mac"
}

# Replace network_interface with BDF and update du_mac_addr for a single VF (DPDK mode)
update_single_network_interface_and_mac() {
    local config_file="$1"
    local bdf="$2"

    log_info "Updating network_interface to BDF: $bdf"

    local tmpfile
    tmpfile=$(mktemp) || {
        log_error "Failed to create temporary file for network update"
        return 1
    }

    local mac
    mac=$(get_mac_for_bdf "$bdf")

    local replaced=0
    while IFS= read -r line || [ -n "$line" ]; do
        if echo "$line" | grep -qE "^[[:space:]]*network_interface:" && [ "$replaced" -eq 0 ]; then
            local indent
            indent=$(echo "$line" | sed -n 's/^\([[:space:]]*\).*/\1/p')
            echo "${indent}network_interface: $bdf" >> "$tmpfile"
            log_info "Set network_interface to: $bdf"
            replaced=1
        elif echo "$line" | grep -qE "^[[:space:]]*du_mac_addr:" && [ "$replaced" -eq 1 ]; then
            local indent
            indent=$(echo "$line" | sed -n 's/^\([[:space:]]*\).*/\1/p')
            if [ -n "$mac" ]; then
                echo "${indent}du_mac_addr: $mac" >> "$tmpfile"
                log_info "Set du_mac_addr to: $mac"
            else
                log_warn "Could not determine MAC for BDF $bdf, keeping original"
                echo "$line" >> "$tmpfile"
            fi
        else
            echo "$line" >> "$tmpfile"
        fi
    done < "$config_file"

    if ! mv "$tmpfile" "$config_file"; then
        log_error "Failed to update config file with network interface"
        rm -f "$tmpfile"
        return 1
    fi

    return 0
}

#==============================================================================
# Signal Handling
#==============================================================================

DU_PID=""
terminate() {
    if [ -n "$DU_PID" ]; then
        log_info "Forwarding SIGTERM to odu (PID $DU_PID)"
        kill -TERM "$DU_PID" 2>/dev/null
        wait "$DU_PID"
    fi
    exit 0
}

#==============================================================================
# Main Execution Functions
#==============================================================================

# Tell the O1 adapter that the DU has started, clearing a pending restart
# request so that its health endpoint reports healthy again
notify_o1_restarted() {
    if ! curl -sf -o /dev/null --retry 5 --retry-connrefused --retry-delay 1 \
        -X POST "http://localhost:${O1_HEALTHCHECK_PORT}/restarted"; then
        log_warn "Could not notify the O1 adapter that the DU has started"
    fi
}

# Prepend the F1 bind address, as the CU chart does for N2/N3. Skipped when the config sets a
# bind address in f1ap or f1u itself: a second one would add an SCTP multi-homing address or a
# second F1-U socket.
inject_f1_bind() {
    local config_file="$1"
    local ip="${BIND_ADDR:-$POD_IP}"
    if awk '/^[^ #]/ {sec=$1} sec ~ /^f1(ap|u):/ && /^[[:space:]]+-?[[:space:]]*bind_addrs?:/ {found=1} END {exit !found}' "$config_file"; then
        log_info "The config binds F1 itself, not injecting a bind address"
        return 0
    fi
    if [ -z "$ip" ]; then
        log_error "Neither BIND_ADDR nor POD_IP is set, cannot set the F1 bind address"
        return 1
    fi
    local tmpfile
    tmpfile=$(mktemp) || return 1
    {
        echo "f1ap:"
        echo "  bind_addrs: ${ip}"
        echo "f1u:"
        echo "  socket:"
        echo "    - bind_addr: ${ip}"
    } > "$tmpfile"
    cat "$config_file" >> "$tmpfile"
    mv "$tmpfile" "$config_file" || { rm -f "$tmpfile"; return 1; }
    log_info "F1 bind address: ${ip}"
}

# The DU's F1-U port (F1U_BIND_PORT, the chart's f1.duPort) unless the config sets f1u.bind_port: a CU on the same host
# address holds 2152 for N3. The CU sends to the same port (its f1.duPort).
inject_f1u_port() {
    local config_file="$1"
    [ -n "${F1U_BIND_PORT:-}" ] || return 0
    if awk '/^[^ #]/ {sec=$1} sec == "f1u:" && /^[[:space:]]+bind_port:/ {found=1} END {exit !found}' "$config_file"; then
        log_info "The config sets the F1-U port itself"
        return 0
    fi
    local tmpfile
    tmpfile=$(mktemp) || return 1
    { echo "f1u:"; echo "  bind_port: ${F1U_BIND_PORT}"; cat "$config_file"; } > "$tmpfile"
    mv "$tmpfile" "$config_file" || { rm -f "$tmpfile"; return 1; }
    log_info "F1-U port: ${F1U_BIND_PORT}"
}

process_and_run_du() {
    local config_file="$1"
    # FAPI_ROLE=l1: the FAPI split's odu_low beside the DU (its own copy, no F1: odu_low has no F1 and refuses the keys)
    local name="du-config"
    [ "${FAPI_ROLE:-}" = "l1" ] && name="odu-low"
    local updated_config="${TOSSI_RAN_WORK_DIR:-${TOSSI_RAN_LOG_DIR}}/${name}.yml"

    cp "$config_file" "$updated_config" || log_fatal "Failed to copy config"

    if [ "${FAPI_ROLE:-}" != "l1" ]; then
        inject_f1_bind "$updated_config" || log_fatal "F1 bind address injection failed"
        inject_e2_bind "$updated_config" || log_fatal "E2 bind address injection failed"
        inject_f1u_port "$updated_config" || log_fatal "F1-U port injection failed"
    fi

    update_hal_eal_args "$updated_config" || log_fatal "HAL EAL args update failed"
    update_affinity_cpus "$updated_config" || log_fatal "affinity CPU update failed"

    if [ -n "${DEVICE_BDF}" ] && [ "${HOSTNETWORK}" = "false" ]; then
        if has_ru_ofh_section "$updated_config"; then
            if has_hal_section "$updated_config"; then
                update_single_network_interface_and_mac "$updated_config" "${DEVICE_BDF}" || \
                    log_fatal "DPDK network interface update failed"
            else
                log_fatal "SR-IOV device present with ru_ofh but no hal section — DPDK config required"
            fi
        else
            log_info "No ru_ofh section found, skipping SR-IOV network_interface replacement"
        fi
    fi

    if [ "$PRESERVE_OLD_LOGS" = "true" ]; then
        update_config_paths "$updated_config" || log_fatal "Log path setup failed"
    fi

    cp "$updated_config" "${TOSSI_RAN_LOG_DIR}/${name}-rendered.yml"

    log_info "Starting DU"
    if [ "$ENABLE_OCUDU_O1" != "true" ]; then
        exec stdbuf -oL "$ODU_BIN" -c "$updated_config"
    fi

    # The O1 adapter stops the DU to apply a configuration change, so with O1 the
    # DU runs as a child and main starts it again. setsid keeps signals sent to
    # the process group away from it, terminate forwards them once, and stdin
    # stays attached instead of being redirected from /dev/null.
    setsid stdbuf -oL "$ODU_BIN" -c "$updated_config" 0<&0 &
    DU_PID=$!
    log_info "DU started (PID: $DU_PID)"
    notify_o1_restarted
    wait "$DU_PID"
}

#==============================================================================
# Main Entry Point
#==============================================================================

# E2 to a Near-RT RIC: OCUDU binds E2 to 127.0.0.1 unless the config says otherwise, and the address this pod (or, on
# the host network, this node) reaches the RIC from is only known here. A config whose e2 section names no bind
# address gets the source address of the route to the RIC (its first addrs entry).
inject_e2_bind() {
    local cfg="$1" ric src
    grep -q '^e2:' "$cfg" || return 0
    if awk '/^e2:/{e=1;next} e&&/^[^[:space:]#]/{e=0} e&&/^[[:space:]]+bind_addrs?:/{f=1} END{exit !f}' "$cfg"; then
        return 0
    fi
    ric=$(awk '/^e2:/{e=1;next} e&&/^[^[:space:]#]/{e=0}
        e&&/^[[:space:]]+addrs?:/{a=1; v=$0; sub(/^[^:]*:[[:space:]]*/,"",v); gsub(/[][\047" ]/,"",v); if(v!=""){split(v,x,","); print x[1]; exit}; next}
        e&&a&&/^[[:space:]]*-/{v=$0; sub(/^[[:space:]]*-[[:space:]]*/,"",v); gsub(/[\047" ]/,"",v); print v; exit}
        e&&a&&/^[[:space:]]+[a-z_]+:/{a=0}' "$cfg")
    if [ -z "$ric" ]; then
        log_warn "e2: the config names no RIC address (addrs); the bind address is left as it is"
        return 0
    fi
    src=$(ip -o route get "$ric" 2>/dev/null | sed -n 's/.* src \([^ ]*\).*/\1/p')
    if [ -z "$src" ]; then
        log_error "e2: no route to the Near-RT RIC at ${ric}"
        return 1
    fi
    sed -i "/^e2:/a\\  bind_addrs: [${src}]" "$cfg"
    log_info "E2: bind address ${src} (the route to the Near-RT RIC at ${ric})"
}

main() {
    local config_file="$1"
    [ -z "$config_file" ] && log_fatal "Usage: $0 <config_file>"

    log_info "=== OCUDU DU Entrypoint ==="
    log_info "Config: $config_file"
    log_info "HOSTNETWORK: ${HOSTNETWORK}"
    log_info "TOSSI_RAN_LOG_DIR: ${TOSSI_RAN_LOG_DIR}"
    log_info "PRESERVE_OLD_LOGS: ${PRESERVE_OLD_LOGS}"

    trap terminate SIGTERM SIGINT

    local config_checksum=""
    while true; do
        # Wait for O1 config if enabled
        if [ "$ENABLE_OCUDU_O1" = "true" ]; then
            log_info "O1 enabled, waiting for config file creation"
            local elapsed=0
            local timeout="${CONFIG_CREATE_TIMEOUT}"
            
            # After a restart, wait for the configuration the restart was requested for
            while { [ ! -s "$config_file" ] || [ "$(cksum < "$config_file")" = "$config_checksum" ]; } && \
                [ $elapsed -lt "$timeout" ]; do
                log_info "Waiting for O1 to create config... (${elapsed}/${timeout}s)"
                sleep 1
                elapsed=$((elapsed + 1))
            done
            
            if [ ! -s "$config_file" ]; then
                log_fatal "Timeout after ${timeout}s waiting for config: $config_file"
            fi
            
            if [ "$(cksum < "$config_file")" = "$config_checksum" ]; then
                log_warn "No new config from O1 after ${timeout}s, restarting with the current one"
            else
                log_info "Config file created by O1"
            fi
            config_checksum=$(cksum < "$config_file")
        fi
        
        # Validate config exists
        validate_config_file "$config_file" || log_fatal "Config validation failed"

        # Validate SR-IOV consistency up front
        if [ -n "${DEVICE_BDF}" ] && [ "${HOSTNETWORK}" = "false" ]; then
            if has_ru_ofh_section "$config_file" && has_hal_section "$config_file"; then
                if ! has_hal_eal_args "$config_file"; then
                    log_fatal "SR-IOV DPDK mode: hal section found but eal_args missing"
                fi
            fi
        fi

        process_and_run_du "$config_file"
        local exit_code=$?
        
        # Handle exit
        if [ $exit_code -ne 0 ]; then
            log_error "DU exited with code $exit_code"
            exit $exit_code
        fi
        
        log_info "DU exited cleanly, restarting..."
    done
}

#==============================================================================
# Script Initialization
#==============================================================================

PRESERVE_OLD_LOGS="${PRESERVE_OLD_LOGS:-false}"
CONFIG_CREATE_TIMEOUT="${CONFIG_CREATE_TIMEOUT:-120}"
ENABLE_OCUDU_O1="${ENABLE_OCUDU_O1:-false}"
O1_HEALTHCHECK_PORT="${O1_HEALTHCHECK_PORT:-5000}"
HOSTNETWORK="${HOSTNETWORK:-false}"
ODU_BIN="${ODU_BIN:-odu}"   # odu; with the FAPI split odu_high (the DU container) or odu_low (FAPI_ROLE=l1)
TOSSI_RAN_LOG_DIR="${TOSSI_RAN_LOG_DIR:-/var/log/tossi-ran}"

RESOURCE_EXTENDED="${RESOURCE_EXTENDED:-intel.com/intel_sriov_dpdk}"

# Convert resource name to env var format: foo.bar/baz -> PCIDEVICE_FOO_BAR_BAZ
if [ -n "${RESOURCE_EXTENDED}" ]; then
    env_var_name="PCIDEVICE_$(echo "${RESOURCE_EXTENDED}" | tr 'a-z' 'A-Z' | tr './' '__')"
    DEVICE_BDF="${!env_var_name:-}"
fi

main "$@"
