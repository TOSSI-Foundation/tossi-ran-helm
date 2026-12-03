<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Changelog

## 0.1.0 (2026-11-02)

First version, derived from `ru-emulator` 2.5.3 (ocudu_helm `main` @ `1e934ea`).

### Added
- Raw-socket fronthaul on a host interface: root, `NET_RAW`/`NET_ADMIN`, `hostNetwork`; render
  fails when a config without `dpdk` lacks any of them, or a DPDK config gets no NIC.
- Liveness and readiness probes (`pgrep -x ru_emulator`), Recreate strategy, checksum annotation.
- NOTES with the cells and the KPI table command.

### Changed
- `config` is free-form YAML (`config."ru_emulator.yml"`) instead of a fixed list of fields.
- Default image `localhost/tossi-ran:ubuntu-24.04-avx2-0fc9ea0`, `pullPolicy: IfNotPresent`.
- Default config: the RU end of the `tools/ofh-veth.sh` pair, 20 MHz, eAxC 0 (PRACH 4), VLAN 5,
  BFP 9, wide reception windows, real PRACH preamble injection.
- `persistence.enabled` defaults to `false`; logs on stdout; timestamped log directories only when
  persistence is on.
- Default resources 2 CPU / 2Gi.
