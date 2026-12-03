<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# TOSSI RAN rfsim testbed

Deploys the [TOSSI rfsim testbed](https://tossi.org/docs/ran-integration/rfsim-testbed/) on
Kubernetes: a TOSSI RAN gNB with the rfsimulator radio (`tossi-ran`, `radio.mode rfsim`) and simulated OAI nrUEs
(`oai-nrue-rfsim`), already wired to each other. The 5G core stays outside the chart, as in the
TOSSI docs, which use the OAI CN5G docker compose.

| Subchart | Alias | What |
|---|---|---|
| [tossi-ran](../tossi-ran) | `gnb` | OCUDU gNB (OCUDU-RAN dev_26_10), rfsim server Service `<release>-gnb-rfsim` |
| [oai-nrue-rfsim](../oai-nrue-rfsim) | `ue` | `ue.replicaCount` OAI nrUEs (TOSSI OAI-RAN@rfsim_ocudu), one per pod |

The bare-metal version of this testbed (same code, same config, same core) also passes end to
end on the same test host.

## Quick start (single-node k3s, OAI CN5G in docker on the same host)

**1. Core.** Run OAI CN5G v2.2.1 with docker compose and provision the subscribers, as in the TOSSI
docs: the compose from `OAI-RAN/doc/tutorial_resources/oai-cn5g`, then
`OCUDU-RAN/tools/rfsim/provision.sql` for IMSIs 001010000000001–060. The AMF is 192.168.70.132,
the data network (`oai-ext-dn`) 192.168.70.135.

**2. Images.** The gNB, CU and DU images are pulled from Docker Hub (`adityagairola23`, see
the TOSSI RAN images on docker.io/adityagairola23); the node needs an AVX-512 CPU and internet access, or the images pre-loaded into its
containerd. The UE image (`docker.io/adityagairola23/oai-nrue-rfsim:ubuntu-24.04-595e3af`, TOSSI OAI-RAN
rfsim_ocudu) is pulled the same way; to build it yourself, from the root of this repository:

```bash
docker build -f images/oai-nrue-rfsim/Dockerfile -t docker.io/adityagairola23/oai-nrue-rfsim:ubuntu-24.04-595e3af .
docker save docker.io/adityagairola23/oai-nrue-rfsim:ubuntu-24.04-595e3af | sudo k3s ctr images import -
```

**3. Install.**

```bash
helm dependency build charts/tossi-ran-rfsim-testbed
helm install rfsim charts/tossi-ran-rfsim-testbed --set ue.replicaCount=8
```

**4. Test end to end.** Quick check built into the chart: waits for every UE to attach, then
pings the data network through each UE's tunnel:

```bash
helm test rfsim --logs
```

Full check with throughput: This waits for every UE to attach, then runs ping and iperf3 (downlink,
then uplink, all UEs at once) through each UE's tunnel to the data network:

```bash
tools/k8s-e2e.sh -r rfsim -e oai-ext-dn
```

**5. Scale or remove.** `helm upgrade rfsim charts/tossi-ran-rfsim-testbed --reset-then-reuse-values --set ue.replicaCount=4`
removes UEs 5–8, and each deregisters cleanly. Use `--reset-then-reuse-values` (Helm 3.14+), not
`--reuse-values`: after a chart update, `--reuse-values` keeps the old release's values without the
chart's new defaults, and templates that read a new key fail. `helm uninstall rfsim` removes
everything except the last `helm test` pod (`rfsim-e2e-test`), which is kept so its log can be read;
delete it with `kubectl delete pod rfsim-e2e-test`.

**Debugging.** The gNB logs at `warning` (NGAP and RRC at `info`); the per-UE scheduler metrics are
always written. `--set gnb.logLevel=info` logs every layer the way the TOSSI docs do, at roughly
460 MB an hour with 8 UEs.

## CU and DU instead of one gNB

`-f values-cu-du.yaml` replaces the gNB with a CU ([tossi-ran-cu](../tossi-ran-cu)) and a DU
([tossi-ran-du](../tossi-ran-du)) joined over F1; the UEs dial the DU's rfsim Service. Same network
modes: the CU takes the gNB's place towards the core, the DU stays on the pod network.

```bash
helm install rfsim charts/tossi-ran-rfsim-testbed -f charts/tossi-ran-rfsim-testbed/values-cu-du.yaml --set ue.replicaCount=8
tools/k8s-rfsim-regression.sh -s     # both cores, 1/4/8 UEs, as CU + DU
```

## Pointing at another core

The core settings live in one place, `global.core`. Both subcharts read them: the gNB patches
its config (AMF address, cell PLMN/TAC/slice and the AMF tracking-area list), and the UEs derive
their IMSIs from the PLMN and use the DNN and slice. Empty keeps the TOSSI OAI CN5G defaults.

```bash
helm install rfsim charts/tossi-ran-rfsim-testbed -f charts/tossi-ran-rfsim-testbed/values-pod-network.yaml \
  --set global.core.amfAddr=10.43.12.34 --set-string global.core.plmn=99970,global.core.dnn=internet \
  --set tests.dataNetwork=10.45.0.1
```

| Key | gNB | UEs | Default (empty) |
|---|---|---|---|
| `global.core.amfAddr` | `cu_cp.amf.addr` | — | 192.168.70.132 |
| `global.core.plmn` | `cell_cfg.plmn`, TA list | IMSI prefix (padded to 15 digits) | 00101 |
| `global.core.tac` | `cell_cfg.tac`, TA list | — | 1 |
| `global.core.sst` / `sd` | `cell_cfg.slicing`, TA list | NSSAI of the UE and its PDU session | SST 1, no SD |
| `global.core.dnn` | — | PDU session DNN | oai |

The subscribers (IMSI `<plmn><imsiBase+N>`, key and OPc: `ue.subscriber.*`, OAI defaults
otherwise) must exist in that core. `tests.dataNetwork` is the address the `helm test` pings.

## Other cores

[examples/open5gs](../../examples/open5gs) runs the same testbed against Open5GS in the cluster
(pod-network mode, `global.core` pointing at it), validated with 1, 4 and 8 UEs.

## Network modes

| Mode | Values | Use when | Notes |
|---|---|---|---|
| **Host network** (testbed default) | `gnb.network.hostNetwork: true`, `gnb.network.bindAddress: 192.168.70.129` | The core runs on the same node outside Kubernetes, e.g. OAI CN5G docker compose (the TOSSI setup) | The gNB uses the node's network like the bare-metal testbed and binds N2/N3 to the node's address on the core network. UEs stay on the pod network and reach the gNB through its rfsim Service. NetworkPolicy does not apply to the gNB. This is ocudu-gnb's documented testing mode. |
| **Pod network** | `-f values-pod-network.yaml` | The core runs in the cluster, or is routable from pods without NAT | The gNB (or CU) binds N2/N3 to its pod IP (ocudu-gnb's default). With OAI CN5G in docker on the same node, run `sudo tools/core-pod-routing.sh apply` first. Docker drops traffic forwarded into its networks from pods, and flannel would NAT N3. |
| **Pod network + LoadBalancer** | `gnb.service.enabled: true`, `gnb.service.advertisedAddress` | External core that must reach the gNB at a LoadBalancer IP | Inherited unchanged from tossi-ran. |

In every mode the UEs send user traffic through their PDU session (`oaitun_ue1`), not the pod
network. Bind to the tunnel (`ping -I oaitun_ue1`, `iperf3 -B <tunnel ip>`), or add
`ue.tunnel.routes`.

## Validated

On a single-node test cluster (k3s v1.36.5, 12 CPUs, OAI CN5G v2.2.1 in docker), with host
network and `tools/k8s-e2e.sh`. Download and upload are aggregates over all UEs, iperf3 TCP for 12 s.

| UEs | Attached | DL agg | UL agg | Ping | Bare metal (same host) DL agg |
|---|---|---|---|---|---|
| 1 | 1/1 | 32.2 Mbps | 11.7 Mbps | 0% loss, 42 ms | 37.0 Mbps |
| 4 | 4/4 in 22 s | 20.2 Mbps | 13.7 Mbps | 0% loss | 21.4 Mbps |
| 8 | 8/8 in 50 s | 13.3 Mbps | 10.2 Mbps | 0% loss | 14.6 Mbps |

## Values

Every key of a subchart can be set under its alias (`gnb.*`, `ue.*`). The testbed sets:

| Key | Default | Description |
|---|---|---|
| `gnb.resources` | requests 4 CPU / 6Gi, limits 8 CPU / 6Gi | Fits a 12-CPU node that also runs the UEs |
| `ue.enabled` | `true` | Deploy the UEs |
| `ue.replicaCount` | `1` | Number of UEs |
| `ue.rfsim.serverAddr` | `{{ .Release.Name }}-gnb-rfsim` | The gNB subchart's rfsim Service |
| `global.core.*` | empty | Core settings shared by both subcharts (see above) |
| `tests.enabled` / `dataNetwork` / `pingCount` / `attachTimeout` | `true` / `192.168.70.135` / `3` / `600` | `helm test` hook |
| `tests.iperf.enabled` | `false` | Also run iperf3 DL per UE (servers at `basePort + N` on the data network) |
| `gnb.network.hostNetwork` / `bindAddress` | `true` / `192.168.70.129` | Host-network mode for a docker core on the same node (see above) |

The gNB's cell (`gnb.config`) and the UEs' `ue.radio` must describe the same cell; both default to
the TOSSI 40 MHz n78 cell. Release names containing `gnb` are refused unless you set
`ue.rfsim.serverAddr` yourself, because the gNB subchart then shortens its Service name.
