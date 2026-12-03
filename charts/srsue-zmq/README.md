<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# srsUE over ZeroMQ

One simulated 5G NR UE, srsUE of [srsRAN 4G](https://github.com/srsran/srsRAN_4G) 23.11, with the
ZeroMQ radio: the UE side of tossi-ran's `radio.mode zmq`. The configuration is the OCUDU srsUE
tutorial's (docs.ocudu.org, tutorials/srsue): 5G SA, 10 MHz FDD in band 3 at 15 kHz.

```bash
helm install gnb charts/tossi-ran -f charts/tossi-ran/values-zmq.yaml   # gNB downlink socket: gnb-tossi-ran-zmq:2000
helm install ue charts/srsue-zmq                                         # UE uplink socket:   ue-srsue-zmq:2001
tools/k8s-e2e.sh -r ue -e oai-ext-dn
```

The link is two ZeroMQ socket pairs: each side binds its transmit socket and connects its receive
socket to the other's. `zmq.gnbAddr` here and `radio.zmq.ueAddr` in the gNB must name each other's
Service. gNB and UE run in lockstep, so one gNB serves exactly one srsUE.

The pod is Ready once the PDU session is up (`tun_srsue` has an address); deleting it detaches
the UE. It runs as root with `NET_ADMIN`, `NET_RAW`, `MKNOD` and `SYS_NICE`, like the OAI UE chart.

## Prerequisites

- The image: build [images/srsue-zmq/Dockerfile](../../images/srsue-zmq/Dockerfile) and import it
  into the node's containerd.
- A gNB in mode zmq whose cell matches `radio` (band, PRBs, sample rate).
- The subscriber in the core. The defaults are the TOSSI testbed's OAI CN5G subscribers (IMSI
  001010000000001, its K and OPc, DNN `oai`).

## Parameters

| Key | Default | Description |
|---|---|---|
| `zmq.gnbAddr` | `gnb-tossi-ran-zmq:2000` | The gNB's downlink socket, `host:port` |
| `zmq.txPort` | `2001` | This UE's uplink socket, served as `<fullname>:<txPort>` |
| `zmq.baseSrate` | `11.52e6` | Sample rate of the link; the gNB's `base_srate` |
| `radio.band` / `nofPrb` / `srate` | `3` / `52` / `11.52e6` | Must describe the gNB's cell |
| `radio.txGain` / `rxGain` | `50` / `40` | Simulated gains |
| `subscriber.imsi` / `imei` | `001010000000001` / `353490069873319` | |
| `subscriber.key` / `opc` / `existingSecret` | OAI CN5G defaults / `""` | K and OPc, in a Secret |
| `subscriber.dnn` | `oai` | APN of the PDU session |
| `logLevel` | `warning` | srsUE log level, to stdout |
| `tunnel.routes` | `[]` | Destinations routed through `tun_srsue` once it is up |
| `extraArgs` | `[]` | Extra srsue arguments, e.g. `--log.mac_level=info` |

## License

The chart: BSD-3-Clause-Open-MPI. The image contains srsRAN 4G under AGPL-3.0.
