#!/bin/bash

# SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

# This script runs the TOSSI RAN CU (ocu) binary with the provided configuration file.
# - BIND_ADDR (network.bindAddress) replaces POD_IP for N2/N3, in any network mode: with
#   hostNetwork it names the node address that faces the core.
# - Prepends the F1 bind address (F1_BIND_ADDR, else POD_IP) as cu_cp.f1ap.bind_addrs and
#   cu_up.f1u.socket[].bind_addr, unless the config binds F1 itself.
# - When HOSTNETWORK=false, injects POD_IP into cu_cp.amf.bind_addr and
#   cu_up.ngu.socket[].bind_addr. When USE_EXT_CORE=true, also sets ext_addr to LB_IP.
# - If PRESERVE_OLD_LOGS=true, log file paths are updated with a timestamp and a
#   'current' symlink is created for easy navigation.
# - The runtime config is written to ${TOSSI_RAN_WORK_DIR} (falling back to ${TOSSI_RAN_LOG_DIR}),
#   keeping the log volume free of mutable runtime state.
# - The rendered config is snapshotted to ${TOSSI_RAN_LOG_DIR}/cu-config-rendered.yml.
# - The binary is restarted automatically on clean exit.
# - SIGTERM/SIGINT are forwarded gracefully to the ocu process.
#
# Usage: ./entrypoint.sh /etc/config/cu-config.yml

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

# Inject POD_IP into cu_cp.amf.bind_addr and cu_up.ngu.socket[].bind_addr, except where
# IPsec protects that interface.
# When USE_EXT_CORE=true, also sets cu_up.ngu.socket[].ext_addr to LB_IP.
# Prepend the F1 bind address: F1-C (cu_cp.f1ap) and F1-U (cu_up.f1u), on F1_BIND_ADDR or the
# pod IP. F1 stays on the pod address when BIND_ADDR moves N2/N3 to the core-facing one: the
# DU reaches the CU through its F1-C Service, which leads to the pod address. Skipped when the
# config binds F1 itself, so as not to add a second SCTP address or F1-U socket.
inject_f1_bind() {
    local config_file="$1"
    local ip="${F1_BIND_ADDR:-$POD_IP}"
    if awk '/^[^ #]/ {sec=$1; sub2=""} /^  [^ #]/ {sub2=$1}
            ((sec == "cu_cp:" && sub2 == "f1ap:") || (sec == "cu_up:" && sub2 == "f1u:")) && /^[[:space:]]+-?[[:space:]]*bind_addrs?:/ {found=1}
            END {exit !found}' "$config_file"; then
        log_info "The config binds F1 itself, not injecting a bind address"
        return 0
    fi
    if [ -z "$ip" ]; then
        log_error "Neither F1_BIND_ADDR nor POD_IP is set, cannot set the F1 bind address"
        return 1
    fi
    local tmpfile
    tmpfile=$(mktemp) || return 1
    {
        echo "cu_cp:"
        echo "  f1ap:"
        echo "    bind_addrs: ${ip}"
        echo "cu_up:"
        echo "  f1u:"
        echo "    socket:"
        echo "      - bind_addr: ${ip}"
    } > "$tmpfile"
    cat "$config_file" >> "$tmpfile"
    mv "$tmpfile" "$config_file" || { rm -f "$tmpfile"; return 1; }
    log_info "F1 bind address: ${ip}"
}

# The DUs' F1-U port (F1U_PEER_PORT, the chart's f1.duPort) unless the config sets cu_up.f1u.peer_port: tossi-ran-du
# binds it instead of 2152, which N3 holds on a host address the CU and DU share.
inject_f1u_peer_port() {
    local config_file="$1"
    [ -n "${F1U_PEER_PORT:-}" ] || return 0
    if awk '/^[^ #]/ {sec=$1; sub2=""} /^  [^ #]/ {sub2=$1}
            sec == "cu_up:" && sub2 == "f1u:" && /^[[:space:]]+peer_port:/ {found=1} END {exit !found}' "$config_file"; then
        log_info "The config sets the DUs' F1-U port itself"
        return 0
    fi
    local tmpfile
    tmpfile=$(mktemp) || return 1
    { echo "cu_up:"; echo "  f1u:"; echo "    peer_port: ${F1U_PEER_PORT}"; cat "$config_file"; } > "$tmpfile"
    mv "$tmpfile" "$config_file" || { rm -f "$tmpfile"; return 1; }
    log_info "DUs' F1-U port: ${F1U_PEER_PORT}"
}

inject_ip_overrides() {
    local config_file="$1"

    if [ "${HOSTNETWORK}" = "true" ] && [ -z "${BIND_ADDR}" ]; then
        log_info "HOSTNETWORK=true and no BIND_ADDR, skipping IP override injection"
        return 0
    fi
    local bind_ip="${BIND_ADDR:-$POD_IP}"

    # A protected interface binds its protected address from the config. A pod-address
    # bind_addr placed first would win, and it would leave outside the tunnel.
    if [ "${IPSEC_PROTECT_N2}" = "true" ] && [ "${IPSEC_PROTECT_N3}" = "true" ]; then
        log_info "IPSEC_PROTECT_N2=true and IPSEC_PROTECT_N3=true, skipping IP override injection"
        return 0
    fi

    if [ -z "$bind_ip" ]; then
        log_error "POD_IP not set, cannot inject IP overrides"
        return 1
    fi

    if [ "${USE_EXT_CORE}" = "true" ] && [ -z "$LB_IP" ]; then
        log_error "USE_EXT_CORE=true but LB_IP not set"
        return 1
    fi

    log_info "Injecting IP overrides (bind_addr=${bind_ip}, USE_EXT_CORE=${USE_EXT_CORE})"

    local tmpfile
    tmpfile=$(mktemp) || {
        log_error "Failed to create temporary file for IP injection"
        return 1
    }

    {
        if [ "${IPSEC_PROTECT_N2}" != "true" ]; then
            echo "cu_cp:"
            echo "  amf:"
            echo "    bind_addr: ${bind_ip}"
        fi
        if [ "${IPSEC_PROTECT_N3}" != "true" ]; then
            echo "cu_up:"
            echo "  ngu:"
            echo "    socket:"
            echo "      - bind_addr: ${bind_ip}"
            if [ "${USE_EXT_CORE}" = "true" ]; then
                echo "        ext_addr: ${LB_IP}"
            fi
        fi
    } > "$tmpfile"

    cat "$config_file" >> "$tmpfile"

    if ! mv "$tmpfile" "$config_file"; then
        log_error "Failed to inject IP overrides into config"
        rm -f "$tmpfile"
        return 1
    fi

    log_info "Successfully injected IP overrides"
    return 0
}

#==============================================================================
# Signal Handling
#==============================================================================

CU_PID=""
terminate() {
    if [ -n "$CU_PID" ]; then
        log_info "Forwarding SIGTERM to ocu (PID $CU_PID)"
        kill -TERM "$CU_PID" 2>/dev/null
        wait "$CU_PID"
    fi
    exit 0
}

#==============================================================================
# Main Execution Functions
#==============================================================================

# Tell the O1 adapter that the CU has started, clearing a pending restart
# request so that its health endpoint reports healthy again
notify_o1_restarted() {
    if ! curl -sf -o /dev/null --retry 5 --retry-connrefused --retry-delay 1 \
        -X POST "http://localhost:${O1_HEALTHCHECK_PORT}/restarted"; then
        log_warn "Could not notify the O1 adapter that the CU has started"
    fi
}

process_and_run_cu() {
    local config_file="$1"
    local updated_config="${TOSSI_RAN_WORK_DIR:-${TOSSI_RAN_LOG_DIR}}/cu-config.yml"

    cp "$config_file" "$updated_config" || log_fatal "Failed to copy config"

    inject_ip_overrides "$updated_config" || log_fatal "IP override injection failed"
    inject_f1_bind "$updated_config" || log_fatal "F1 bind address injection failed"
    inject_f1u_peer_port "$updated_config" || log_fatal "F1-U peer port injection failed"
    inject_e2_bind "$updated_config" || log_fatal "E2 bind address injection failed"

    if [ "$PRESERVE_OLD_LOGS" = "true" ]; then
        update_config_paths "$updated_config" || log_fatal "Log path setup failed"
    fi

    cp "$updated_config" "${TOSSI_RAN_LOG_DIR}/cu-config-rendered.yml"

    log_info "Starting CU"
    if [ "$ENABLE_OCUDU_O1" != "true" ]; then
        exec stdbuf -oL ocu -c "$updated_config"
    fi

    # The O1 adapter stops the CU to apply a configuration change, so with O1 the
    # CU runs as a child and main starts it again. setsid keeps signals sent to
    # the process group away from it, terminate forwards them once, and stdin
    # stays attached instead of being redirected from /dev/null.
    setsid stdbuf -oL ocu -c "$updated_config" 0<&0 &
    CU_PID=$!
    log_info "CU started (PID: $CU_PID)"
    notify_o1_restarted
    wait "$CU_PID"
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

    log_info "=== OCUDU CU Entrypoint ==="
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

        process_and_run_cu "$config_file"
        local exit_code=$?

        if [ $exit_code -ne 0 ]; then
            log_error "CU exited with code $exit_code"
            exit $exit_code
        fi
        
        log_info "CU exited cleanly, restarting..."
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
IPSEC_PROTECT_N2="${IPSEC_PROTECT_N2:-false}"
IPSEC_PROTECT_N3="${IPSEC_PROTECT_N3:-false}"
TOSSI_RAN_LOG_DIR="${TOSSI_RAN_LOG_DIR:-/var/log/tossi-ran}"
USE_EXT_CORE="${USE_EXT_CORE:-false}"

main "$@"
