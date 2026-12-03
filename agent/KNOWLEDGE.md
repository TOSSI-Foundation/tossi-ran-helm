<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# What running every TOSSI RAN stack taught us

From the test campaign of 2026-11-02..04: every Docker Hub image, every stack of the NMS's RAN Deploy tab, on a
single-node RKE2 cluster with OAI CN5G (docker) and TossiCore (RKE2), a LiteOn O-RU and simulated UEs. The values that
were specific to that server (addresses, NICs, MACs) are not here. The agent reads them from each cluster.

## Images and nodes
- Every RAN process runs from an image, through these charts. Nothing is built or run on a host. The FAPI split
  (L1 + xFAPI + L2) is not deployable from images yet: no image carries the xFAPI bridge.
- The kubelet deletes unused images when the node's disk is above 85% (image GC). An image that exists only on the
  node, such as a local UE image imported from docker, is gone after a while and the pod sits in ImagePullBackOff.
  Push such images to a registry the nodes pull from. Otherwise the agent re-imports them before each deploy, which it
  can do only when it runs on that node.
- The `*-commercial-*` and `*-fapi` images fail a dry run without their hardware (DPDK device, accelerator,
  xFAPI peer): exit 103 then is not a broken image.

## CPU and host networking
- The gNB chart's default asks for a Guaranteed 6 CPUs. A second gNB on a node that also runs a core stays Pending
  ("Insufficient cpu"). For two gNBs side by side, request 2 and limit 6.
- Every containerPort of a hostNetwork pod becomes a hostPort. Two host-network gNBs collide on the rfsimulator port
  (4043) and on remote control (8001). A gNB that dials out to the UE needs `radio.rfsim.exposePort=false`.
- A hostNetwork Deployment with a hostPort deadlocks a RollingUpdate: the new pod cannot bind until the old one is
  gone. Use the Recreate strategy (the leo-tracker chart does).
- A host-network gNB binds N2/N3 to a node address. That address is the node's source address toward the AMF
  (`ip route get <AMF>`), not some fixed IP. Two gNBs on one node need two addresses on that network.

## 5G core
- The gNB and the UEs must match the core on: AMF address, PLMN, TAC, slice (SST, SD), DNN, and the subscriber
  (IMSI, K, OPc).
  - OAI CN5G: PLMN 00101, SST 1 with no SD (it takes none), DNN `oai`, the OAI test SIMs.
  - TossiCore: SD 0x010203 (66051), DNN `internet`, IMSI 001010100000001 and up, K
    5122250214c33e723a5dd523fc145fc0, OPc 981d464c7c52eb6e5036234984ad0bcf.
  - Open5GS (examples/open5gs): DNN `internet`, the oai-nrue-rfsim chart's default K and OPc.
- OAI CN5G has no NGAP Path Switch. After an inter-gNB (Xn) handover the RRC reconfiguration completes, the UE then
  loses its PDU session and is released. Inter-gNB handover needs TossiCore or Open5GS.
- TossiCore's UPF needs its Multus networks (access, core). After a CNI change or a restart of the CNI, the upf pod can
  come up without them: bess-init fails "Nexthop has invalid gateway" and the pod crash-loops. Recreating the pod
  attaches them again. Check the core's pods before blaming the RAN.
- OAI CN5G after a host reboot: every container is "healthy", the UE registers, then gets "PDU Session Establishment
  reject" and its pod never turns Ready (no oaitun_ue1). The SMF log says "UPF selection failed": the SMF and UPF came
  up together and the SMF never set up its PFCP association with the UPF (no "association" line since its start).
  Restarting the SMF (`docker restart oai-smf`) associates it again. The core is the user's: ask first.
- OAI CN5G kills a healthy UE's session out of the blue: "PDU Session Release ... REL_DUE_TO_REACTIVATION", then
  5GMM IMPLICIT_DEREGISTRATION, and the gNB logs "GTPU DL teid=0x000000: Discarded PDU" for every downlink packet. The
  AMF reuses the context of an IMSI that registered before and vanished without deregistering (a helm uninstall of
  its UE pod), but does not stop that context's mobile reachable timer: 116 min after it started ("Started mobile
  reachable timer" in the AMF log) it deregisters whichever UE has that IMSI now. Every stack's first UE is the same
  IMSI, so a run 116 min after an earlier one can lose its session mid-test. Give the run another UE_IMSI_BASE, or
  check the AMF log for timers started ~116 min before the run.

## NTN (rfsimulator, configs/ntn)
- Use the rfsimulator for NTN, not ZMQ: with ZMQ the UE side did not hold.
- NTN stacks are for pings and signalling, not for bulk traffic. An iperf burst drove the gNB to 100 consecutive
  HARQ-ACK KOs and a radio link failure within a second, on Kubernetes and on bare metal alike. With pings only, LEO ran
  300 s and the satellite switch 420 s with no loss. The same config ran 30-40 min on bare metal.
- One UE per NTN gNB: a second UE attaching made the gNB drop the first one.
- The gNB parses the ephemeris epoch once, at start, and the UE must connect while it is fresh. The epoch is stamped
  right before the install, so pull the images first: a pull of minutes makes the UE miss the pass.
- The LEO tracker reads the gNB log from a node directory (hostPath, owned by the gNB's uid 1000) and the UE pod's
  log. Container logs carry a CRI prefix that must be stripped before parsing. GEO keeps no log file: use
  `kubectl logs`.
- The 26.10 gNB takes DL-PRS as `prs.resource_sets[]` (periodicity_slots, comb_size, ...; per resource re_offset,
  symbol_offset). The old flat keys (`comb_offset`) exit with "INI was not able to parse cell_cfg.prs.comb_offset":
  an ntn-pos failing that way is running an old configs/ntn (TOSSI_OCUDU_RAN or ../OCUDU-RAN ahead of ocudu/).
- ntn-pos on the 26.10 image (ba333): `geo_coordinates.high_accuracy.latitude: 90.0` encodes to 2^31, one past the
  NRPPa INTEGER, and the gNB logs "Failed to pack message in TRPInfoResponse - discarding it"; the LMF then times out
  ("trp information request ... received: 0"). The configs use 89.9999999 (OCUDU-RAN 942d310ccb clamps it in the DU,
  not in that image). The LMF's satellite file (TS 38.305 OAM, LMF_NTN_SATELLITES) must carry the run's epoch:
  ntn-pos rewrites it with scripts/lmf_ntn_oam.py at deploy. The OAI LMF auto-locates one SUPI (LMF_AUTO_SUPI,
  imsi-001010000000002 here), so set UE_IMSI_BASE=1. Its fixes are the "NTN Multi-RTT fix" lines of the LMF log:
  the auto position's "Not enough TRP measurements" is its terrestrial solver (needs 3 TRPs) and is expected with one
  satellite.
- tools/ntn-ho.sh sends trigger_handover with its own stdlib WebSocket client (python3): node's global WebSocket
  needs node 22, Ubuntu 22.04 has 12 ("ReferenceError: WebSocket is not defined").
- The HARQ fix (SRBs in HARQ mode A, DRB HARQ feedback disabled) is in both the 26.10 tree and the NTN tree. The KOs
  under load are not a missing config key.

## Configs
- YAML 1.1 readers (PyYAML's default) turn an unquoted PCI address `0000:51:11.0` into the number 3071.0 and an
  all-digit MAC into a number. Any tool that rewrites a gNB config must read it as YAML 1.2 (the gNB does) and quote
  those values.
- The DU (split CU/DU) rejects unknown keys: no CU-only keys in a DU config (pcap.ngap_*, metrics.layers
  pdcp/rrc/ngap).
- A DPDK DU that must keep the EAL cores it was given: `radio.split7_2.keepEalCpus`.
- Remote control (port 8001) has no authentication. On a host-network pod, bind it to 127.0.0.1.

## Split 7.2x with a real O-RU
- The site values (DPDK VF PCI address, RU and DU MACs, VLANs, compression) belong to the site, in its own values
  file (examples/liteon is one). PTP (ptp4l and phc2sys) runs on the node, not in the pod.
- With the LiteOn O-RU, both the gNB and CU+DU attached a real UE. Watch `ofh` late/early counters in the JSON
  metrics: zero late DL slots is the healthy state.

## ISAC (coRAN Labs ISAC node)
- The ISAC node is a UE: it must attach to the gNB like any other, with a SIM the core knows. CSI-RS / TRS flows only
  to an RRC_CONNECTED UE, so its pod keeps a ping running through the tunnel. Without traffic the gNB releases it and
  the sensing stream goes quiet.
- It needs the USRP on the node's own network: host networking, an interface on the USRP's subnet (the reference X410
  is 192.168.20.2 on a 100 GbE port), and a shared 10 MHz / PPS reference. UHD in the image is 4.7.0, which the
  USRP's FPGA image must be compatible with.
- The cell is the gNB's: n78, 100 MHz, 273 PRB, 30 kHz, 3450.72 MHz, SSB 1518 in the reference. At more than 52 PRB
  the CSI-RS period cannot go below 20 ms (TS 38.214 5.1.6.1.1).
- Ports: 5556 is the UE's sensing stream (CSI-RS, this node), 5555 the gNB's own uplink SRS sensing. They are
  different signals.
- Read it as a motion / presence sensor with a Doppler measurement: range does not track the target yet (corr +0.055
  in the reference). Record an empty room first: a mechanical line at 0.83 m/s showed up as a "target" there.

## UE simulator and handover
- The rfsim gNB stacks (rfsim-gnb, rfsim-cu-du) deploy no UEs. Simulated UEs are the ue-sim stack (oai-nrue-rfsim):
  RFSIM names the gNB's rfsim Service (`<name>.<namespace>`, port 4043), and the UE's radio (PRB, SSB, centre
  frequency, band, numerology) is read from that gNB's cell_cfg. A UE whose radio differs from the cell never decodes
  SIB1. OAI's --ssb is known only for the OCUDU rfsim cells (30 kHz: 106 PRB -> 42, 273 PRB -> 180); another cell
  needs UE_SSB.
- Handover (rfsim-ho, tools/rfsim-ho.sh): the UE is the rfsimulator server and both gNBs dial it (same carrier, PCI 1
  and 2, XnAP on the node's loopback 127.0.0.1 <-> 127.0.0.2). Both gNBs are on the host network, so they need two
  N2/N3 addresses on the core's network (BIND, BIND2; the script adds BIND2). After the RRC handover the core must
  switch the N3 path (NGAP Path Switch): OAI CN5G cannot, TossiCore and Open5GS can. A core outside the cluster is given
  as AMF + CORE_PROFILE (its subscriber defaults follow the profile).
- BIND2 must be an address the AMF host answers. One that looks free from the gNB node (no ARP reply) can still be
  held by the core host itself, e.g. a LoadBalancer or external IP of its Kubernetes cluster: the core host then
  never replies to it and gNB 2's N2 times out ("Failed to connect to AMF ... Connection timed out"). tools/rfsim-ho.sh
  pings the AMF from BIND2 first and stops with that message; pick another address.
- A StatefulSet never replaces a pod that was never Ready during a rolling update: a UE the core rejected keeps its old
  settings (e.g. its IMSI) after a helm upgrade. The deploys run `renew <statefulset>`, which deletes the pods still on
  an older revision (only that StatefulSet's).
- User plane with a core on another host (TossiCore): the gNB node must route the UPF's N3 subnet (the address in
  the gNB log "tunnel endpoint to addr=...", e.g. 192.168.252.0/24) via the core host, not its default gateway.
  Uplink GTP-U with no downlink back means the core side (UPF N6/NAT, or the RAN subnet it accepts) is not set up.
- The UE simulator's Ping and Speed (iperf3) tests run from the UE's tunnel (oaitun_ue1). "node" as the iperf3 target
  starts an iperf3 server pod (the UE image, host network) on the UE's node; the core's N6 must route to it.

## AI-RAN (ai-ran-bsr, ai-ran-csi, ai-ran-mcs; AI studio)

- The DU's ML features (BSR periodicity, predictive CSI, UL MCS) and their dataset loggers are in every TOSSI image
  (OCUDU ba333fef16). Without a model file the DU runs its built-in seed model.
- The lifecycle is collect -> train -> shadow -> closed-loop. Dataset logging stays on in every mode (BSR shadow writes
  its predictions into the dataset). UL MCS has no shadow mode upstream: collect, then closed-loop.
- The agent puts the feature's block over the DU config (du.configOverlay, from the stack's `ml` block) with
  `output_dir: /var/log/tossi-ran/ml`: the DU's log folder, which the NMS copies every minute into its runs
  (TOSSI_RAN_RUNS_DIR) and AI studio lists as its data lake. A CSV appears there about a minute after it is written.
- Datasets need uplink traffic: the simulated UEs ping the core's data network (keepalive sidecar, PING_TARGET).
- A model (AI studio, MODEL) reaches the DU as the ConfigMap `<release>-ml-model` (at most ~900 KB) mounted at
  /etc/tossi-ran/ml. BSR and UL MCS reload the file when it changes; a CSI model is read at start, so its deploy restarts
  the DU (pod annotation). The volume is named ml-model: the NMS reads the DU config from the first ConfigMap volume
  whose name has "config".
- Training is a Job of the tossi-ran-ml image (OCUDU's ml/training at ba333fef16, sklearn; torch for the CSI GRU) on the
  selected cluster, on a GPU node when the model wants one and TOSSI_RAN_ML_IMAGE_CUDA is set. The datasets are copied
  in and the model out (kubectl cp): no shared disk with the agent's host. The trainers print their held-out metrics
  (BSR MAE in slots, CSI MAE in CQI beside zero-order hold, UL MCS AUC/Brier); AI studio keeps them with the model.
- One job per kind: one training job and one deploy/stop job can run together, so a training run never blocks stopping a closed-loop stack.

## A node for a real radio (fronthaul, PTP, USRP)

- Stacks with `fronthaul`, `ptp` or `usrp` in their needs are checked against the site values' `fronthaul`, `ptp`
  and `usrp` blocks, and against the gNB config's `ru_ofh` cells (`network_interface` = a VF's PCI address,
  `du_mac_addr` = its MAC). The check runs `nodeprep.py check` (image `tossi-ran-host`) in a privileged pod on the node.
- Fixable (VF count, MAC, VLAN, spoofchk, trust, driver, MTU, rings; no PTP on the port; the USRP's port and UHD
  buffers): a prepare item, done by the deploy before the gNB. Not fixable (no such port, no SR-IOV, IOMMU off, a VF in
  use, no USRP answering): a block. No link on the port: a warning (cable, O-RU power).
- PTP: a ptp4l already on the port (anyone's) is checked with pmc in its own domain, never replaced. With none, the
  deploy installs `charts/tossi-ptp` as release `tossi-ptp-<node>` (G.8275.1 client, phc2sys unless one already runs)
  and waits up to 180 s for SLAVE with |offset| <= 100 ns; not locked: the deploy fails before the gNB.
- Stopping a stack leaves PTP running (shared by the node's stacks). examples/fronthaul.md has the site blocks for
  Intel E810/X710 (vfio-pci) and NVIDIA ConnectX (mlx5_core, trust on, MTU 9600).

