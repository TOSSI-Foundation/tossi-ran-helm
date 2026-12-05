<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# TOSSI RAN: gNB with a selectable radio

A Helm chart for a TOSSI RAN gNB (CU/DU combined) that drives any of four radios, chosen with one
value, `radio.mode`:

| `radio.mode` | Radio | Values file | UEs |
|---|---|---|---|
| `rfsim` (default) | OAI rfsimulator: IQ samples over TCP | [values.yaml](values.yaml) | simulated OAI nrUEs ([oai-nrue-rfsim](../oai-nrue-rfsim)), many per gNB |
| `zmq` | ZeroMQ: IQ samples over TCP | [values-zmq.yaml](values-zmq.yaml) | one simulated srsUE ([srsue-zmq](../srsue-zmq)) |
| `split8` | USRP over UHD (`ru_sdr`) | [values-split8-b210.yaml](values-split8-b210.yaml) (USB), [values-split8-x310.yaml](values-split8-x310.yaml), [values-split8-n310.yaml](values-split8-n310.yaml) (10 GbE) | real UEs over the air |
| `split7_2` | O-RAN 7.2x fronthaul (`ru_ofh`) to an O-RU | [values-split7_2-dpdk.yaml](values-split7_2-dpdk.yaml) (SR-IOV + DPDK), [values-split7_2-socket.yaml](values-split7_2-socket.yaml) (kernel interface), [values-split7_2-ru-emulator.yaml](values-split7_2-ru-emulator.yaml) (test against [tossi-ran-ru-emulator](../tossi-ran-ru-emulator)) | real UEs over the air |

`radio.mode` sets the pod up for the radio (Service and port for the simulated links, the USB
device tree for a B2xx, hostNetwork and capabilities where needed) and **refuses to render** when
`config` drives a different radio or the pod lacks what the radio needs, so a mismatch fails at
`helm install`, not at gNB start. The radio itself is configured in `config` (the gNB YAML),
which each values file replaces with a complete one for its radio.

What each mode needs on the node, how to check it works, and what was tested is in
[docs/radio-modes.md](docs/radio-modes.md).

For a split gNB, CU and DU in separate pods over F1, use [tossi-ran-cu](../tossi-ran-cu) and
[tossi-ran-du](../tossi-ran-du) instead: the DU chart has the same four radios and values files.

Derived from the official `ocudu-gnb` chart 3.15.0
([ocudu_helm](https://gitlab.com/ocudu/ocudu_elements/ocudu_helm) @ `1e934ea`), which covers split 7.2x
and split 8 with real radios; everything it does (SR-IOV, DPDK and hugepages, CPU pinning, O1,
IPsec, NetworkPolicy, LoadBalancer N2/N3) works here unchanged. The gNB is OCUDU-RAN `dev_26_10`
(OCUDU 26.10 with the TOSSI features: rfsimulator, NTN, Sionna, Xn handover), built by
[images/tossi-ran](../../images/tossi-ran/Dockerfile) with all four radio drivers and `ru_emulator`.

## Quick start

```bash
# rfsim, with 4 OAI UEs (or use the tossi-ran-rfsim-testbed chart, which wires both)
helm install gnb charts/tossi-ran
helm install ue charts/oai-nrue-rfsim --set rfsim.serverAddr=gnb-tossi-ran-rfsim --set replicaCount=4

# ZeroMQ, with one srsUE
helm install gnb charts/tossi-ran -f charts/tossi-ran/values-zmq.yaml
helm install ue charts/srsue-zmq

# split 8, USRP B210 on the node's USB 3 port
helm install gnb charts/tossi-ran -f charts/tossi-ran/values-split8-b210.yaml --set core.amfAddr=<AMF>

# split 8, USRP X310 on a 10 GbE port of the node
helm install gnb charts/tossi-ran -f charts/tossi-ran/values-split8-x310.yaml \
  --set network.bindAddress=<node address facing the core> --set core.amfAddr=<AMF>

# split 7.2x, O-RU through SR-IOV VFs and DPDK
helm install gnb charts/tossi-ran -f charts/tossi-ran/values-split7_2-dpdk.yaml --set core.amfAddr=<AMF>

# split 7.2x against the RU emulator on one node, no NIC needed (the test of this repository)
sudo tools/ofh-veth.sh up
helm install ru charts/tossi-ran-ru-emulator
helm install gnb charts/tossi-ran -f charts/tossi-ran/values-split7_2-ru-emulator.yaml \
  --set network.bindAddress=<node address facing the core>
tools/k8s-split72-test.sh
```

The values files carry OCUDU's own example cells (the B200, N310 and RAN550 configs of OCUDU-RAN,
the srsUE tutorial cell for ZeroMQ). For real radios, set the frequency you are licensed for,
the gains for your RF path, and for an O-RU its MAC, VLAN, eAxC IDs, compression and timing from
the O-RU vendor guide or its OCUDU integration guide.

## How it works

```
 rfsim     UE pods ──TCP 4043──▶ Service <fullname>-rfsim ─▶ ┐
 zmq       srsUE ◀──ZMQ 2000 (DL)── Service <fullname>-zmq ─▶ │
           srsUE ──ZMQ 2001 (UL)──▶ srsue Service ◀────────── │ gnb ──N2 SCTP 38412──▶ AMF
 split8    USRP ◀──USB 3 / 10 GbE (UHD)──────────────────────  │     └─N3 GTP-U 2152──▶ UPF ─▶ DN
 split7_2  O-RU ◀──eCPRI/Ethernet (VF+DPDK or raw socket)────  ┘
```

- N2 and N3 bind to the pod IP, injected by the entrypoint (unchanged from `ocudu-gnb`); with
  `network.hostNetwork: true`, to `network.bindAddress`, the node address facing the core.
- `core.amfAddr` (and `core.plmn`, `tac`, `sst`, `sd`) patch the AMF address and the cell's PLMN,
  TAC and slice into `config` at render time, in every mode, and rebuild the AMF tracking-area
  list to match. With none set, `config` is rendered as written.
- `config` may refer to values with template expressions; `values-zmq.yaml` takes the UE's socket
  address from `radio.zmq.ueAddr` that way.

## The image

The published OCUDU images have no rfsimulator driver, and each carries only one of UHD or DPDK. This chart
uses the TOSSI RAN images on Docker Hub instead (`tossifoundation`, every radio driver in each). It picks the image
from `radio.mode` and `image.variant`, and nothing needs building: see the TOSSI RAN images on docker.io/tossifoundation. To run your own
build, set `image.repository` and `image.tag`.

It holds `gnb` with the rfsimulator, ZeroMQ, UHD 4.9 and DPDK 25.11 drivers, `ru_emulator`, the UHD
tools (`uhd_find_devices`, `uhd_usrp_probe`, `uhd_image_loader`) and the B2xx FPGA images. The
default tag is for AVX2 CPUs (`MARCH=x86-64-v3`); build with `MARCH=x86-64-v4` for AVX-512.

## Render-time checks

`helm install` fails, with a message that names the fix, when:

| Mode | Refused |
|---|---|
| all | `radio.mode` is not one of the four; `config` drives another radio (`ru_ofh` outside split7_2, or `ru_sdr.device_driver` other than rfsimulator / zmq / uhd) |
| rfsim | `serverport=` in `config` is not `radio.rfsim.port` |
| zmq | `tx_port` in `config` does not bind `radio.zmq.txPort`; no `rx_port` host (`radio.zmq.ueAddr` empty) |
| split8 | USB USRP (`type=b200`) without `radio.split8.usb.enabled`; the USB tree without `privileged`; a network USRP (`type=x300`, `n3xx`, `x4xx`, `addr=`) without `network.hostNetwork` |
| split7_2 | DPDK (`hal.eal_args`) without hugepages in `resources`; raw sockets (no `hal`) without `network.hostNetwork`, `NET_RAW` and `NET_ADMIN`, or as non-root |
| hostNetwork | no `network.bindAddress` and no `bind_addr` in `config` |

[tools/chart-checks.sh](../../tools/chart-checks.sh) renders every values file, validates the
manifests, tries each refused combination, and has the image's `gnb --dryrun` parse every
rendered config. A config parsing is not a radio working: only rfsim has been run end to end, see
[docs/radio-modes.md](docs/radio-modes.md).

## Parameters

| Key | Default | Description |
|---|---|---|
| `radio.mode` | `rfsim` | `rfsim`, `zmq`, `split8` or `split7_2` |
| `radio.rfsim.port` | `4043` | rfsim server port; must match `serverport=` in `config` |
| `radio.rfsim.service.type` / `nodePort` / `annotations` | `ClusterIP` / `""` / `{}` | The `<fullname>-rfsim` Service; `NodePort`/`LoadBalancer` for UEs outside the cluster |
| `radio.zmq.txPort` | `2000` | The gNB's downlink ZeroMQ socket, Service `<fullname>-zmq` |
| `radio.zmq.ueAddr` | `""` (`ue-srsue-zmq:2001` in values-zmq.yaml) | The UE's uplink socket, `host:port` |
| `radio.zmq.service.*` | `ClusterIP` | As for rfsim |
| `radio.split8.usb.enabled` | `false` (`true` in values-split8-b210.yaml) | Mount the host's `/dev/bus/usb` for a USB USRP; needs `securityContext.privileged` |
| `radio.split8.usb.hostPath` | `/dev/bus/usb` | Host USB device tree |
| `core.amfAddr` / `plmn` / `tac` / `sst` / `sd` | `""` | Patch the AMF address, cell PLMN/TAC/slice into `config`; fall back to `global.core.*` |
| `logLevel` | `""` (config: `warning`, NGAP/RRC `info`) | Overrides `log.all_level`; `info` for debugging |
| `network.hostNetwork` | `false` | Required for network USRPs and for raw-socket fronthaul |
| `network.bindAddress` | `""` | N2/N3 bind address injected at start; required with hostNetwork |
| `sriovConfig.enabled` / `extendedResourceName` | `false` (`true` in values-split7_2-dpdk.yaml) | SR-IOV VF for DPDK fronthaul, as in ocudu-gnb |
| `networkPolicy.ingress.simulatedUes.enabled` / `from` | `true` / any pod in the namespace | With NetworkPolicy on, admit simulated UEs to the rfsim/ZeroMQ port (and, for zmq, allow egress to them) |

All other parameters are those of `ocudu-gnb`; see the comments in [values.yaml](values.yaml) and
the guides in [docs/](docs/) (SR-IOV, hugepages, network modes, security, O1, IPsec, storage).

## What differs from ocudu-gnb

| Area | ocudu-gnb 3.15.0 | tossi-ran |
|---|---|---|
| Radios | split 7.2 or split 8, by image (`gnb-dpdk` / `gnb-uhd`) and config | rfsim, ZeroMQ, split 8, split 7.2 in one image, by `radio.mode` |
| Image | `ocudu/gnb-dpdk` (avx512) | `tossifoundation/tossi-ran-<radio>-mono[-<variant>]` from OCUDU-RAN dev_26_10 (avx512), from `radio.mode` and `image.variant` |
| Default `config` | split 7.2 cell | TOSSI rfsim cell (40 MHz n78), AMF 192.168.70.132 (OAI CN5G), logs at `warning` with per-UE scheduler metrics |
| Checks of config against the pod | — | per mode, see above |
| USB USRP | not handled | `radio.split8.usb` |
| `sriovConfig.enabled` | `true` | `false` (`true` in the DPDK values file) |
| `resources` | 4 CPU / 4Gi | 6 CPU / 6Gi (software PHY); per mode in the values files |
| `persistence.enabled` | `true` (hostPath) | `false` (emptyDir) |
| `core.*`, `logLevel`, `network.bindAddress`, template expressions in `config` | — | added |
| NetworkPolicy core rules | Open5GS labels, 10.0.0.0/8 | OAI CN5G network 192.168.70.128/26; plus `simulatedUes` |

## Logs and metrics

`gnb.log` is written to `persistence.mountPath` (`/var/log/tossi-ran`), with per-UE scheduler metrics
(CQI, MCS, BLER, HARQ) once a second, and for split 7.2 the fronthaul metrics (`enable_ru`):
packets on time, early and late per direction, and PRACH occasions missed. The layers log at
`warning` (NGAP and RRC at `info`), about 4 MB an hour with 8 UEs; `logLevel: info` logs every
PDU (about 460 MB an hour), for debugging only.

```bash
kubectl exec deploy/gnb-tossi-ran -- grep -a "Scheduler UE" /var/log/tossi-ran/gnb.log | tail
kubectl exec deploy/gnb-tossi-ran -- grep -a "OFH sector#0 metrics" /var/log/tossi-ran/gnb.log | tail -1
```

## License

BSD-3-Clause-Open-MPI, as `ocudu-gnb`. See [LICENSE](LICENSE).
