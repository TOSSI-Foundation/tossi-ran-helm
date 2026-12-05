<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# OAI nrUE over rfsimulator

A Helm chart for simulated 5G NR UEs: OAI `nr-uesoftmodem` connected over the **rfsimulator** to
a gNB such as `tossi-ran` (`radio.mode rfsim`). One pod is one UE, so `replicaCount` is the number of UEs.

The UE is built from [TOSSI OAI-RAN, branch `rfsim_ocudu`](https://github.com/TOSSI-Foundation/OAI-RAN/tree/rfsim_ocudu)
and started with the same arguments as the [TOSSI rfsim testbed](https://tossi.org/docs/ran-integration/rfsim-testbed/)
harness `rfsim_multi_ue.sh`. The chart replaces the harness's per-UE network namespace with a pod.

## How it works

- A **StatefulSet**: pod `<fullname>-N` is UE `N+1` and uses IMSI
  `printf(subscriber.imsiFormat, subscriber.imsiBase + N + 1)`. For example, pod 0 is
  `001010000000001`, the harness's UE 1.
- Each UE dials `rfsim.serverAddr:rfsim.serverPort` (the gNB's rfsim Service). The name is
  resolved by the UE, so a Service name works.
- **Ready** means registered with a PDU session: `oaitun_ue1` has an IPv4 address. With the
  default `podManagementPolicy: OrderedReady`, UE N+1 starts only once UE N is Ready. That is the
  harness's attach stagger: UEs attaching all at once queue in the core, and the gNB releases any
  that wait more than 3 s for their PDU session.
- **Liveness** restarts a UE that has no PDU session 2 minutes after starting. A UE whose session
  was released stays idle and never retries, so the restart is the harness's retry loop.
- **Deleting a pod deregisters the UE.** catatonit (PID 1) forwards SIGTERM to `nr-uesoftmodem`,
  which sends a NAS Deregistration Request and exits within 5 s. A hard kill would leave the UE
  registered in the core and attached in the gNB, and the next attach would stall.
- Once the PDU session is up, the entrypoint sets the tunnel MTU (1400) and any `tunnel.routes`.

## Prerequisites

1. **The image.** `docker.io/tossifoundation/oai-nrue-rfsim` on Docker Hub, built with
   [`images/oai-nrue-rfsim/Dockerfile`](../../images/oai-nrue-rfsim/Dockerfile); the nodes pull it.
2. **A gNB with rfsimulator**, for example `tossi-ran`, whose cell matches `radio`. The
   defaults are the TOSSI 40 MHz n78 cell; for 100 MHz use `radio.prb=273` and `radio.ssb=180`.
3. **The subscribers in the core.** The defaults match the TOSSI testbed's OAI CN5G database:
   IMSIs `001010000000001`–`060`, DNN `oai`, SST 1, and OAI's built-in key and OPc.
4. **Pod privileges.** The UE creates a TUN interface, so it runs as root in its pod with
   `NET_ADMIN`, `NET_RAW`, `MKNOD` and `SYS_NICE`, but not privileged. The namespace's Pod
   Security level must allow these capabilities (Privileged; Baseline rejects `NET_ADMIN`).

## Installation

```bash
helm install ues charts/oai-nrue-rfsim \
  --set rfsim.serverAddr=gnb1-tossi-ran-rfsim \
  --set replicaCount=4
```

Check attach and send traffic through UE 1 (192.168.70.135 is OAI CN5G's data network):

```bash
kubectl get pods -l app.kubernetes.io/instance=ues -w
kubectl exec ues-oai-nrue-rfsim-0 -- ping -c 5 -I oaitun_ue1 192.168.70.135
```

[`tools/k8s-e2e.sh`](../../tools/k8s-e2e.sh) runs the whole check (attach, ping, and concurrent
iperf3 downlink and uplink through every UE) and prints a per-UE summary.

## Parameters

| Key | Default | Description |
|---|---|---|
| `replicaCount` | `1` | Number of UEs (at most 64 with this OAI build) |
| `image.repository` / `image.tag` | `docker.io/tossifoundation/oai-nrue-rfsim` / `ubuntu-24.04-595e3af` | UE image (TOSSI OAI-RAN rfsim_ocudu, commit 595e3af) |
| `podManagementPolicy` | `OrderedReady` | `OrderedReady` attaches UEs one by one; `Parallel` starts all at once |
| `rfsim.serverAddr` | `""` (required) | gNB rfsim Service or IP; rendered with `tpl` |
| `rfsim.serverPort` | `4043` | gNB rfsim port |
| `radio.prb` / `numerology` / `band` / `frequency` / `ssb` | `106` / `1` / `78` / `3489420000` / `42` | Must describe the gNB's cell |
| `radio.uecapFile` | `/opt/oai-nr-ue/etc/uecap_ports1.xml` | UE capability file in the image |
| `subscriber.imsiFormat` | `""` (= `00101%010d`) | IMSI printf format; empty derives it from `global.core.plmn` |
| `subscriber.imsiBase` | `0` | Offset for running several UE groups against one core |
| `subscriber.key` / `opc` | `""` | K and OPc (hex); empty uses OAI's defaults. Stored in a Secret |
| `subscriber.existingSecret` | `""` | Existing Secret with keys `key` and `opc` |
| `subscriber.dnn` / `sst` / `sd` | `""` (= `oai` / `1` / none) | PDU session DNN and S-NSSAI (SD decimal); empty falls back to `global.core.*` |
| `tunnel.mtu` | `1400` | `oaitun_ue1` MTU |
| `tunnel.routes` | `[]` | Destinations routed through the tunnel |
| `extraArgs` | `[]` | Extra `nr-uesoftmodem` arguments |
| `terminationGracePeriodSeconds` | `15` | Time for deregistration on delete |
| `securityContext` | caps listed above | Container security context |
| `readinessProbe` / `livenessProbe` | see values.yaml | PDU-session based probes |
| `resources` | requests 500m/512Mi, limits 2/2Gi | Required: cpu and memory in both |
| `nodeSelector` / `tolerations` / `affinity` | empty | Scheduling |

## License

The chart is published alongside `tossi-ran`. The image contains OAI software under the
OAI Public License v1.1 (see `/licenses/LICENSE` in the image).
