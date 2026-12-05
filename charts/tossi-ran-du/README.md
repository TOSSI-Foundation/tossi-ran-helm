<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# tossi-ran-du: TOSSI RAN DU with a selectable radio

The DU (`odu`: radio, PHY, MAC, RLC) of a split TOSSI RAN gNB. It connects over F1 to a
[tossi-ran-cu](../tossi-ran-cu), which holds RRC, PDCP and the N2/N3 interfaces to the core. The radio
is chosen with `radio.mode`, exactly as in the gNB chart [tossi-ran](../tossi-ran), with the same values
files, here holding DU configs:

| `radio.mode` | Radio | Values file |
|---|---|---|
| `rfsim` (default) | OAI rfsimulator, simulated OAI nrUEs | [values.yaml](values.yaml) |
| `zmq` | ZeroMQ, one simulated srsUE | [values-zmq.yaml](values-zmq.yaml) |
| `split8` | USRP over UHD | [values-split8-b210.yaml](values-split8-b210.yaml), [values-split8-x310.yaml](values-split8-x310.yaml), [values-split8-n310.yaml](values-split8-n310.yaml) |
| `split7_2` | O-RAN 7.2x fronthaul to an O-RU | [values-split7_2-dpdk.yaml](values-split7_2-dpdk.yaml), [values-split7_2-socket.yaml](values-split7_2-socket.yaml), [values-split7_2-ru-emulator.yaml](values-split7_2-ru-emulator.yaml) |

Node preparation, checks and test status per radio: [tossi-ran docs/radio-modes.md](../tossi-ran/docs/radio-modes.md).

Derived from the official `ocudu-du` chart 1.14.0
([ocudu_helm](https://gitlab.com/ocudu/ocudu_elements/ocudu_helm) @ `1e934ea`). Its templates, values,
Services (F1-C, F1-U), SR-IOV/DPDK handling, O1 and IPsec are unchanged apart from the names.

## Quick start

```bash
# The CU first (it holds the AMF connection), then the DU, pointed at the CU's F1-C Service
helm install cu charts/tossi-ran-cu
helm install du charts/tossi-ran-du --set f1.cuAddr=cu-tossi-ran-cu-f1c
helm install ue charts/oai-nrue-rfsim --set rfsim.serverAddr=du-tossi-ran-du-rfsim

# any other radio: its values file, same f1.cuAddr
helm install du charts/tossi-ran-du -f charts/tossi-ran-du/values-split8-b210.yaml --set f1.cuAddr=cu-tossi-ran-cu-f1c
```

The DU retries F1 until the CU answers (`f1ap.retry_connection`), so the order is not strict. The
[tossi-ran-rfsim-testbed](../tossi-ran-rfsim-testbed) chart installs CU, DU and UEs together
(`values-cu-du.yaml`).

## F1

| | DU (this chart) | CU (tossi-ran-cu) |
|---|---|---|
| F1-C (SCTP 38472) | connects to `f1.cuAddr` (`f1ap.addrs`) | listens; Service `<release>-tossi-ran-cu-f1c` |
| F1-U (GTP-U) | binds 2152, sends to the CU's 2151 (`f1u.peer_port`) | binds 2151 (`cu_up.f1u.bind_port`), as N3 holds 2152 |
| bind address | `network.bindAddress`, else the pod IP | `f1.bindAddress`, else the pod IP |

The entrypoint writes the bind address into the config (`f1ap.bind_addrs`,
`f1u.socket[].bind_addr`), as upstream's CU entrypoint does for N2/N3, unless the config sets
one itself. F1AP tells each end where the other's F1-U is, so F1-U goes pod to pod. With
`hostNetwork` (split 8 over 10 GbE, split 7.2 raw sockets) the pod IP is the node's address.

The cell's PLMN and TAC must be in the CU's tracking area. Every values file here and the CU's
default use PLMN 00101, TAC 1, SST 1; for another network set the same `core.plmn`, `core.tac`,
`core.sst` on both releases.

## What differs from ocudu-du

| Area | ocudu-du 1.14.0 | tossi-ran-du |
|---|---|---|
| Image | `registry.gitlab.com/ocudu/ocudu/images/du-dpdk` | `tossifoundation/tossi-ran-<radio>-du[-<variant>]` from `radio.mode` and `image.variant` |
| Radio | the config's `ru_*` section, unchecked | `radio.mode` with render-time checks and a values file per radio; rfsim/zmq Service and port; B2xx USB device |
| F1 addresses | in the config, by hand | `f1.cuAddr` sets `f1ap.addrs`; the entrypoint fills in the bind addresses |
| `core.*`, `logLevel` | none | override the cell's PLMN/TAC/slice and `log.all_level` |
| SR-IOV | on by default | off by default; `values-split7_2-dpdk.yaml` turns it on |
| Default config | B200 example with loopback F1 addresses | the TOSSI rfsim cell (40 MHz n78) |
| NetworkPolicy | admits ocudu-cu, ocudu-cu-cp, ocudu-cu-up | admits tossi-ran-cu, and simulated UEs on the rfsim/zmq port |
| Timestamped log folders | whenever `persistence.preserveOldLogs` (default true) | only with `persistence.enabled`: an emptyDir loses them anyway, and the log keeps one path for the test tools |
| Names | `/var/log/ocudu`, `ocudu-*` | `/var/log/tossi-ran`, `tossi-ran-*` |

## License

BSD-3-Clause-Open-MPI, as `ocudu-du`. See [LICENSE](LICENSE).
