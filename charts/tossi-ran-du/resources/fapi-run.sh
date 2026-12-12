#!/bin/bash
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
# One process of the FAPI split's chain, odu-low -> xfapi -> odu-high (the DU pod, fapi.enabled), in that order; with
# fapi.l1.kind aerial the first is aerial-l1 (NVIDIA Aerial's cuphycontroller, "L1 is ready!") and xfapi's ready line
# "nvIPC secondary attached to PRIMARY":
#
#   fapi-run.sh NAME PREV READY -- CMD...
#
#   NAME   this process (odu-low or aerial-l1, xfapi, odu-high)
#   PREV   the process it attaches to, which must be ready first (- for none)
#   READY  what (a grep -E pattern) its own output prints once it is ready for the next one: odu-low "waiting for
#          peer" (its APP log at info: the xSM memzone is up and it waits up to 60 s for xFAPI, its "started" comes only
#          after xFAPI attached), xfapi "OCUDU-L1 peer attached on pair 0", odu-high "DU started"
#
# Its output goes to the container log as always and to $D/NAME.log, which READY is matched in (and the NMS keeps with
# each run: FAPI_LOG_DIR); $D/NAME.ready then holds the chain's epoch (the container's startupProbe reads it:
# Kubernetes starts the next container after it).
#
# A restart of any of the three restarts all three, in order: a process that comes back within the same epoch (it
# failed) starts a new epoch and stops the other two, whose own restarts join that epoch. odu_high alone again
# against an xFAPI and an odu_low still holding its old attach does not come up (the crash loop this replaces).
set -u
name=$1 prev=$2 ready=$3
shift 4
D=/run/fapi   # the pod's fapi-state volume, shared by the three
mkdir -p "$D"

exec 9>"$D/lock"
flock 9
[ -s "$D/epoch" ] || echo 0 > "$D/epoch"
E=$(cat "$D/epoch")
if [ "$(cat "$D/$name.epoch" 2>/dev/null)" = "$E" ]; then
    E=$((E + 1))
    echo "$E" > "$D/epoch"
    rm -f "$D"/*.ready
    echo "fapi-run: $name restarted: restarting the chain (epoch $E): L1, xfapi, odu-high in order"
    for p in /proc/[0-9]*; do
        c=$(tr '\0' ' ' < "$p/cmdline" 2>/dev/null) || continue
        case $c in
            *fapi-run*) ;;
            *"odu_low -c"* | *"xfapi_ocudu"* | *"xfapi_aerial_ocudu"* | *"odu_high -c"* | *cuphycontroller_scf*) [ "${p#/proc/}" != $$ ] && kill -TERM "${p#/proc/}" 2>/dev/null ;;
        esac
    done
fi
echo "$E" > "$D/$name.epoch"
rm -f "$D/$name.ready"
flock -u 9
exec 9>&-

if [ "$prev" != - ]; then
    echo "fapi-run: $name waits for $prev (epoch $E)"
    until [ "$(cat "$D/$prev.ready" 2>/dev/null)" = "$(cat "$D/epoch")" ]; do sleep 1; done
    echo "fapi-run: $prev is ready, starting $name"
fi

: > "$D/$name.log"
# the ready text, looked for in this process's own output (a file grep also sees a last line with no newline yet)
( until grep -qE "$ready" "$D/$name.log" 2>/dev/null; do sleep 0.5; done; echo "$E" > "$D/$name.ready" ) &
exec > >(exec tee -a "$D/$name.log") 2>&1
exec "$@"
