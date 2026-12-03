<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Changelog

## 0.3.0 (2026-11-02)

- CU and DU instead of one gNB: subcharts `tossi-ran-cu` (alias `cu`) and `tossi-ran-du` (alias
  `du`), off by default, and `values-cu-du.yaml`, which turns them on and the gNB (`gnb.enabled`,
  new) off, and points the UEs at the DU's rfsim Service.
- Renamed from `ocudu-rfsim-testbed`; the gNB subchart is `tossi-ran` 0.3.0.

## 0.2.0 (2026-11-02)

### Changed
- The gNB subchart is `tossi-ran` 0.2.0 (renamed from `ocudu-gnb-rfsim`, now with a selectable
  radio; the testbed uses its default, rfsim). The alias stays `gnb`, so resource names, values
  under `gnb:` and the UE's `{{ .Release.Name }}-gnb-rfsim` server address are unchanged; only
  `gnb.rfsim.*` moved to `gnb.radio.rfsim.*`.
- Default gNB image OCUDU-RAN dev_26_10 (`localhost/tossi-ran:ubuntu-24.04-avx2-0fc9ea0`).

## 0.1.0 (2026-10-29)

First version: `ocudu-gnb-rfsim` 0.1.0 (alias `gnb`) and `oai-nrue-rfsim` 0.1.0 (alias `ue`), with
the UEs pointed at the gNB's rfsim Service and gNB resources sized for a 12-CPU single node.

Default network mode: host network for the gNB (`bindAddress` 192.168.70.129), for OAI CN5G in
docker on the same node; `values-pod-network.yaml` for pod-network mode. Validated with 1/4/8 UEs.
`global.core` (AMF address, PLMN, TAC, slice, DNN) shared by both subcharts; `helm test` hook
(attach + ping through every UE, optional iperf3).

`helm test` waits until exactly `ue.replicaCount` UE pods exist: after a scale-down, UEs that are
still deregistering counted as ready.
