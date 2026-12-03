<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Changelog


## 0.3.0 (2026-11-02)

- Names: TOSSI RAN instead of OCUDU for everything the chart owns. Log and pcap directory
  `/var/log/tossi-ran` (was `/var/log/ocudu`), runtime directory `/run/tossi-ran`, hostPath
  default `/var/lib/tossi-ran-logs`, entrypoint `entrypoint-tossi-ran.sh`, environment
  `TOSSI_RAN_LOG_DIR` / `TOSSI_RAN_WORK_DIR`. Upstream names stay where they name upstream
  things (`o1.enable_ocudu_o1`, the O1 YANG model, registries).
- `networkPolicy.*.xn` peers: `tossi-ran` and `tossi-ran-cu` (the new CU chart).
- New sibling charts for a split gNB: `tossi-ran-cu` and `tossi-ran-du`.
## 0.2.0 (2026-11-02)

Renamed from `ocudu-gnb-rfsim` to `tossi-ran`: one gNB chart for every radio. Release names stay
yours; resources are now `<release>-tossi-ran-*` (the `tossi-ran-rfsim-testbed` alias `gnb` keeps
its names).

### Added
- `radio.mode`: `rfsim` (default), `zmq`, `split8` or `split7_2`. It sets the pod up for the
  radio and checks `config` and the pod against it at render time (`tossi-ran.validateRadio`,
  replacing `validateRfsim`): driver and port for the simulated radios; USB tree and privileged
  for a USB USRP, hostNetwork for a network USRP; hugepages for DPDK fronthaul, hostNetwork,
  `NET_RAW`/`NET_ADMIN` and uid 0 for raw-socket fronthaul.
- Values files with a complete config per radio: `values-zmq.yaml` (srsUE tutorial cell),
  `values-split8-b210.yaml`, `values-split8-x310.yaml`, `values-split8-n310.yaml` (OCUDU B200 and
  N310 examples, X310 40 MHz), `values-split7_2-dpdk.yaml` (OCUDU RAN550 example with SR-IOV, DPDK,
  hugepages), `values-split7_2-socket.yaml` (kernel interface), `values-split7_2-ru-emulator.yaml`
  (test against `tossi-ran-ru-emulator` over a veth pair).
- `radio.zmq.*`: the `<fullname>-zmq` Service for the gNB's downlink ZeroMQ socket, and
  `ueAddr` for the UE's uplink socket.
- `radio.split8.usb`: mounts the host's `/dev/bus/usb` for B2xx USRPs.
- Template expressions in `config` (rendered with `tpl`), so a config can take values such as
  `radio.zmq.ueAddr`.
- `docs/radio-modes.md`: node preparation, checks and test status per radio.
- NOTES per mode (UE connection for rfsim/zmq, `uhd_find_devices` for split 8, fronthaul
  metrics for split 7.2).

### Changed
- `rfsim.*` moved to `radio.rfsim.*` (`enabled` dropped: the Service exists in mode rfsim).
- `networkPolicy.ingress.rfsimUes` renamed `simulatedUes`; it covers the ZeroMQ port, and in mode
  zmq also allows egress to the UE.
- Default image `localhost/tossi-ran:ubuntu-24.04-avx2-0fc9ea0`: OCUDU-RAN `dev_26_10` (OCUDU 26.10
  with the TOSSI features) with the rfsimulator, ZeroMQ, UHD 4.9 and DPDK 25.11 drivers and
  `ru_emulator`, from `images/tossi-ran/Dockerfile`.
- Default config sets `pusch.dmrs_additional_position: 2`: OCUDU 26.10 lowered the default to 1,
  which OAI nrUE mis-decodes.
- The hostNetwork check also accepts `cu_cp.amf.bind_addrs` (the 26.10 name).
- `networkPolicy.ingress.xn.from` admits `tossi-ran` pods instead of `ocudu-gnb-rfsim`.

## 0.1.0 (2026-10-29)

First version, derived from `ocudu-gnb` 3.15.0 (ocudu_helm `main` @ `1e934ea`). Everything not
listed here behaves as in that chart.

### Added
- `logLevel`: overrides `log.all_level` in `config` (e.g. `info` for debugging).
- `core.amfAddr`/`plmn`/`tac`/`sst`/`sd` (falling back to `global.core.*`): patch the config at
  render time and rebuild `cu_cp.amf.supported_tracking_areas`; with none set the config text is
  passed through unchanged.
- `network.bindAddress`: N2/N3 bind address injected by the entrypoint in any mode (pod IP when
  empty), so `network.hostNetwork: true` works with the stock config; render fails on hostNetwork
  with no bind address.
- `rfsim` values block and `templates/service-rfsim.yaml`: a Service on TCP 4043 (the gNB is the
  rfsimulator server; simulated UEs dial in), plus a named container port `rfsim`.
- Render-time check (`tossi-ran.validateRfsim`): with `rfsim.enabled`, `config` must use
  `device_driver: rfsimulator` with `serverport` equal to `rfsim.port`.
- `networkPolicy.ingress.rfsimUes`: admits UEs to the rfsim port when NetworkPolicy is on.
- `networkPolicy.ingress.xn.from` also admits `ocudu-gnb-rfsim` pods, for two-gNB handover.
- NOTES print the rfsim Service address and the UE `--rfsimulator.*` arguments.

### Changed
- Default log levels: `all_level: warning`, `ngap_level`/`rrc_level: info` (TOSSI uses `info`
  for everything: ~460 MB of gnb.log an hour with 8 UEs, measured, against ~4 MB now). The
  per-UE scheduler metrics are logged regardless.
- Default image: `localhost/ocudu-gnb-rfsim:ubuntu-24.04-avx2-552c32d`, built from TOSSI
  OCUDU-RAN branch `rfsim` with `images/ocudu-gnb-rfsim/Dockerfile`; `pullPolicy: IfNotPresent`.
- Default `config`: TOSSI `configs/gnb_rfsim.yaml` (40 MHz, n78, `ru_sdr` with
  `device_driver: rfsimulator`) instead of the split 7.2 `ru_ofh` config; AMF 192.168.70.132 (OAI
  CN5G docker compose); logs under `/var/log/tossi-ran`; per-UE scheduler metrics in the log.
- `sriovConfig.enabled` defaults to `false`.
- `persistence.enabled` defaults to `false` (emptyDir instead of a hostPath).
- Default resources 6 CPU / 6Gi (was 4 / 4Gi): the software PHY needs the extra CPU.
- NetworkPolicy core rules name the OAI CN5G network (192.168.70.128/26) instead of Open5GS labels
  and 10.0.0.0/8.
- README rewritten for the rfsimulator use case.

### Removed
- Upstream CI files (`.gitlab-ci.yml`, `ci/`) and the CNTi badge.
