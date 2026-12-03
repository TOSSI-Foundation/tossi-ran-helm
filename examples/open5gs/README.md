<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Example: the rfsim testbed with Open5GS as the 5G core

Runs `tossi-ran-rfsim-testbed` against **Open5GS** inside the same cluster instead of the OAI CN5G
docker compose of the TOSSI docs. The gNB uses **pod-network mode** (the ocudu-gnb default): it
binds N2/N3 to its pod IP and reaches the AMF and UPF over the cluster network, so no host
networking or firewall change is needed.

Open5GS comes from Gradiant's `open5gs` Helm chart (2.3.8, Open5GS 2.7.5), installed as ordinary
namespaced resources. The official ocudu_helm repository's example uses Gradiant's
`open5gs-operator` instead; the plain chart needs no CRDs or cluster-wide RBAC.

| File | What |
|---|---|
| [open5gs-values.yaml](open5gs-values.yaml) | Open5GS: 5G SA only, PLMN 001/01, TAC 1, SST 1, DNN `internet`, subscribers 1–8 |
| [iperf-server.yaml](iperf-server.yaml) | iperf3 servers on ports 5201–5208, the "data network" for throughput tests |
| [testbed-values.yaml](testbed-values.yaml) | Testbed: pod-network mode and `global.core` for this Open5GS |

## Steps

```bash
# 1. Open5GS (wait until every pod is 1/1 Running; PCF and UDR restart a few times while
#    MongoDB starts, which is normal)
helm install open5gs oci://registry-1.docker.io/gradiantcharts/open5gs --version 2.3.8 \
  -n open5gs --create-namespace -f examples/open5gs/open5gs-values.yaml
kubectl -n open5gs get pods -w

# 2. iperf3 servers
kubectl -n open5gs apply -f examples/open5gs/iperf-server.yaml

# 3. The testbed, pointed at this core
AMF=$(kubectl -n open5gs get svc open5gs-amf-ngap -o jsonpath='{.spec.clusterIP}')
DN=$(kubectl -n open5gs get pod -l app.kubernetes.io/name=iperf-server -o jsonpath='{.items[0].status.podIP}')
helm install rfsim charts/tossi-ran-rfsim-testbed -n open5gs -f examples/open5gs/testbed-values.yaml \
  --set global.core.amfAddr=$AMF --set tests.dataNetwork=$DN

# 4. Test
helm test rfsim -n open5gs --logs
tools/k8s-e2e.sh -n open5gs -r rfsim -D $DN
```

`ue.replicaCount` up to 8 matches the provisioned subscribers; add more `open5gs-dbctl` lines in
`open5gs-values.yaml` for more UEs.

## Validated

Fresh install on a single-node test cluster (k3s v1.36.5, 12 CPUs), `tools/k8s-e2e.sh` with iperf3
TCP for 12 s, all UEs at once:

| UEs | Attached | DL agg | UL agg | Ping | Same testbed with OAI CN5G (DL agg) |
|---|---|---|---|---|---|
| 1 | 1/1 | 31.8 Mbps | 10.7 Mbps | 0% loss, 40 ms | 32.2 Mbps |
| 4 | 4/4 in 30 s | 18.9 Mbps | 12.3 Mbps | 0% loss | 20.2 Mbps |
| 8 | 8/8 in 49 s | 11.9 Mbps | 9.7 Mbps | 0% loss | 13.3 Mbps |

`helm test` PASS 8/8. Internet works through the UPF's NAT (8.8.8.8 from a UE tunnel, 0% loss).
After the run, the PFCP error counters were all zero: UPF "Cannot find PFCP-Node", SMF "No PFCP
session establishment response", AMF "PDU session establishment reject".

At install the first UE may restart once: the gNB and UE pods start together, the UE dials the
rfsim Service before the gNB listens, retries for about 16 s and exits, and Kubernetes restarts it.

## What had to be set, and why

- **The NRF's serving PLMN (`nrf.config.servingList`).** Every Open5GS NF registers under it.
  Changing only the AMF's PLMN leaves the NRF at the chart's 999/70; the SCP then treats the UEs'
  PLMN 001/01 as roaming, looks for a SEPP, fails discovery, and the AMF rejects registration with
  cause 95 ("semantically incorrect message", after an HTTP 400 from authentication).
- **The PLMN quoted (`"001"`, `"01"`)**, so the leading zeros survive.
- **PFCP through a headless Service (`upf.services.pfcp.clusterIP: None`).** The SMF and the
  UPF both send from UDP 8805 and both start transactions. Through the chart's ClusterIP Service
  the conntrack entries of the DNAT clash: the UPF saw SMF requests from a remapped source port
  ("Cannot find PFCP-Node … :59647"), and one PFCP Session Establishment response was lost, which
  rejected a UE's PDU session. The headless Service makes the SMF talk to the UPF pod directly.
- **The 4G components and the SEPP off.** They are not used by 5G SA, and the PCRF would leave the
  SMF retrying Diameter.

## Changing a running Open5GS

Install with the final values. Changing the configuration of a running core means restarting its
NFs, and restarting them all at once leaves stale state behind:
- old pods re-register with the restarted NRF just before they go, and the SCP keeps routing to
  them ("No route to host", registration reject cause 9);
- the SMF keeps retrying the old UPF pod ("No UPF available").

Restart in dependency order instead: NRF, then SCP, then the other control-plane NFs, then the
UPF, then the SMF. Or uninstall and install again, as above. The gNB reconnects to a restarted
AMF by itself; after a fresh Open5GS install the AMF's ClusterIP changes, so upgrade the testbed
with the new `global.core.amfAddr`.
