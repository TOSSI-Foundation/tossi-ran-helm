<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Changelog

## 0.1.0 (2026-10-29)

First version.

- StatefulSet of OAI `nr-uesoftmodem` UEs over rfsimulator, one pod per UE; the pod ordinal picks
  the IMSI, numbered like the TOSSI harness `rfsim_multi_ue.sh`.
- Readiness on PDU session (tunnel address), `OrderedReady` attach stagger, and liveness that
  restarts a UE left without a session.
- Graceful deregistration on pod deletion (catatonit forwards SIGTERM).
- Subscriber key and OPc in a Secret (chart-created or existing); OAI defaults when unset.
- Render-time checks: required `rfsim.serverAddr` and resources, at most 64 UEs, hex key and OPc.
- Fixed during the first deployment: the tunnel loop ran under `set -e`/`pipefail` and died on the
  first lookup before the tunnel existed, leaving the MTU at 1500.
- `subscriber.imsiFormat`, `dnn`, `sst`, `sd` default to empty and fall back to `global.core.*`
  (IMSI prefix from the PLMN), then to the OAI CN5G defaults.
