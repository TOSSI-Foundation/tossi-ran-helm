<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Radio modes: what each needs, how to check it, what was tested

`radio.mode` picks the radio; the matching values file carries a complete gNB config for it and
the pod settings it needs. This guide covers the node side, the checks that tell a working radio
from a broken one, and the state of testing. Commands assume the chart is installed as release
`gnb` (pod `deploy/gnb-tossi-ran`) in the current namespace.

Only rfsim has been run end to end. "Config parses" means `gnb --dryrun` accepted the rendered
config. That checks option names, types and ranges only: it does not open the radio, and it
passes even when the binary lacks the driver the config names.

| Mode | Values file | Verified in this repository | Not verified yet, and what it needs |
|---|---|---|---|
| rfsim | values.yaml | End to end on Kubernetes with OAI nrUEs: attach, ping, iperf3 at 1/4/8 UEs, Open5GS and OAI CN5G (OCUDU-RAN 552c32d and dev_26_10) | - |
| zmq | values-zmq.yaml | Chart renders; config parses. The image used for testing was built without the ZeroMQ driver, so the gNB has never started in this mode | Everything at run time: the full image, then srsUE end to end (no hardware needed) |
| split8 | values-split8-{b210,x310,n310}.yaml | Chart renders; config parses. Nothing at run time: the image used for testing was built without the UHD driver, and a start fails with `Factory for radio type uhd not found`. rfsim shares the gNB's lower PHY with split 8, but not UHD, a real sample clock, RF, or a real UE | The UHD driver (full image); device discovery and FPGA match; streaming without underflows/overflows on the node; RF (frequency accuracy, gains); a UE attaching over the air. Needs a USRP and a UE: the team |
| split7_2 | values-split7_2-ru-emulator.yaml | Against the TOSSI RAN RU emulator on one node, raw sockets: N2 up, cell up, DL/UL C-plane and U-plane, BFP compression, eAxC mapping, the emulator's PRACH preamble detected on 99% of occasions and answered with a RAR | A UE attach (the emulator stops after the RAR); DPDK; PTP; on-time delivery within a real O-RU's windows (about 80% on the test host, which is not real-time tuned); a real O-RU's own settings and RF. Needs an O-RU, PTP and a UE: the team |
| split7_2 | values-split7_2-{dpdk,socket}.yaml | Chart renders; the socket config parses. The DPDK config needs the full image even to parse | Everything on an O-RU, as above; DPDK against the emulator once the full image exists |
| CU + DU (tossi-ran-cu, tossi-ran-du), rfsim | tossi-ran-du values.yaml | End to end on Kubernetes with OAI nrUEs over F1: attach, ping, iperf3 at 1/4/8 UEs, Open5GS and OAI CN5G, `helm test` 8/8 (dev_26_10, 2026-11-02) | - |
| CU + DU, split7_2 | tossi-ran-du values-split7_2-ru-emulator.yaml | Against the RU emulator, as for the gNB: N2 on the CU, F1 up, fronthaul clean, PRACH detected on 98% of occasions, RARs | As for the gNB |
| CU + DU, zmq / split8 / split7_2 DPDK | tossi-ran-du values-{zmq,split8-*,split7_2-dpdk}.yaml | Chart renders; config parses in odu (DPDK: needs the full image) | As for the gNB, plus nothing CU/DU-specific |

[tools/chart-checks.sh](../../../tools/chart-checks.sh) repeats the offline checks for every
values file.

## A split gNB: CU and DU

Every radio also works with the gNB split into a CU ([tossi-ran-cu](../../tossi-ran-cu)) and a DU
([tossi-ran-du](../../tossi-ran-du)) joined over F1. The DU chart has the same `radio.mode` and a
values file per radio, holding DU configs; everything in this guide about a radio applies to the
DU, and the CU needs nothing from the node.

```bash
helm install cu charts/tossi-ran-cu --set core.amfAddr=<AMF>
helm install du charts/tossi-ran-du -f charts/tossi-ran-du/values-<radio>.yaml --set f1.cuAddr=cu-tossi-ran-cu-f1c
```

Checks on top of the radio's: the CU prints `N2: Connection to AMF on ... completed` and
`F1-C: Listening for new connections`, and the DU starts its cell once F1 Setup is done. Run
[tools/k8s-split72-test.sh](../../../tools/k8s-split72-test.sh) with `-g <du release> -c <cu release>`.

## Common to the real radios (split 8, split 7.2)

- **Real time.** The PHY has to keep up with the air interface. Use a bare-metal node (virtual
  machines' timers are usually too coarse: see "Why bare metal" below), CPU frequency governor `performance`, and
  for split 7.2 a low-latency or real-time kernel with the gNB's cores isolated. The upstream
  `tuned` and `rt-tests` charts set up and measure this; `cyclictest` maximum latency should
  stay well under 50 µs.
- **Whole cores.** Set requests equal to limits with integer CPUs (the values files do) and run
  the kubelet with the `static` CPU manager policy, so the gNB's real-time threads get cores of
  their own.
- **The core.** `core.amfAddr` (and `plmn`, `tac`, `sst`) to match the 5G core; the subscribers'
  SIMs programmed with its keys. With `network.hostNetwork: true`, `network.bindAddress` is the
  node address facing the core.
- **Frequency and power.** The values files use the source tree's example `dl_arfcn` and gains. Use a band
  and frequency you are licensed for, start with cabled RF and attenuators, then raise gains.

## rfsim

Nothing on the node. Many UEs per gNB (64 with the OAI build used here).

```bash
helm install rfsim charts/tossi-ran-rfsim-testbed --set ue.replicaCount=4
tools/k8s-e2e.sh -r rfsim -e oai-ext-dn
```

## zmq

Nothing on the node. One srsUE per gNB: a ZeroMQ link is two socket pairs between one gNB and
one UE, which run in lockstep (neither advances without the other). The cell is the OCUDU srsUE
tutorial's, 10 MHz FDD in band 3 at 15 kHz, which srsUE supports.

```bash
helm install gnb charts/tossi-ran -f charts/tossi-ran/values-zmq.yaml   # radio.zmq.ueAddr ue-srsue-zmq:2001
helm install ue charts/srsue-zmq                                         # zmq.gnbAddr gnb-tossi-ran-zmq:2000
tools/k8s-e2e.sh -r ue -e oai-ext-dn
```

The srsUE image is [images/srsue-zmq](../../../images/srsue-zmq/Dockerfile) (srsRAN 4G 23.11).
The UE uses IMSI 001010000000001 by default; give it another one when OAI UEs of the testbed run
against the same core.

## split 8: USRP over UHD

The gNB runs the whole PHY and streams IQ samples to the USRP. The image has UHD 4.9; a
networked USRP's FPGA must match it (`uhd_usrp_probe` says so if not).

### B200 / B210 (USB 3)

- Plug the USRP into a USB 3 port; `lsusb` on the node shows `2500:0020`.
- Nothing else on the node: the pod runs privileged as root with the host's `/dev/bus/usb`
  mounted (a B2xx re-enumerates after UHD loads its firmware, so a single device node cannot be
  passed in), and the FPGA and firmware images are in the image.

```bash
helm install gnb charts/tossi-ran -f charts/tossi-ran/values-split8-b210.yaml --set core.amfAddr=<AMF>
kubectl exec deploy/gnb-tossi-ran -- uhd_find_devices
kubectl logs deploy/gnb-tossi-ran | grep -E "B200|USB|Cell pci|N2:|gNB started"
```

Working: `Detected Device: B210`, `Operating over USB 3`, `Cell pci=1, bw=20 MHz ...`,
`N2: Connection to AMF ... completed`, `==== gNB started ===`, and no stream of `U`/`O`/`L`
characters (underflow, overflow, late) on the console. `Operating over USB 2` means the wrong port
or cable: 20 MHz will not keep up.

### X300 / X310, N300 / N310 / N320 (10 GbE)

On the node, for the port cabled to the USRP:

```bash
sudo ip addr add 192.168.40.1/24 dev <port>        # X310 SFP+ 0 with the XG image: 192.168.40.2
sudo ip link set <port> mtu 9000 up                # N310 SFP+ 0: 192.168.10.2, host 192.168.10.1/24
sudo sysctl -w net.core.rmem_max=33554432 net.core.wmem_max=33554432
```

Make these persistent with netplan and `/etc/sysctl.d/`. The pod uses `hostNetwork`: UHD tells
the USRP to stream to the address it sees on the link, which must be this port.

```bash
helm install gnb charts/tossi-ran -f charts/tossi-ran/values-split8-x310.yaml \
  --set network.bindAddress=<node address facing the core> --set core.amfAddr=<AMF>
kubectl exec deploy/gnb-tossi-ran -- uhd_usrp_probe --args addr=192.168.40.2 | head -30
```

An FPGA from another UHD version stops `uhd_usrp_probe` with a compatibility-number error. Load
the matching image from the pod (it needs internet to download it, or build the image with
`UHD_IMAGES="b2xx|x3xx|n3xx"` to bake those images in), then power-cycle the USRP:

```bash
kubectl exec deploy/gnb-tossi-ran -- uhd_image_loader --args type=x300,addr=192.168.40.2,fpga=XG
```

An N3xx runs its own Linux: bring its SD-card image to the same UHD version first (Ettus
documentation), then load the FPGA the same way with `type=n3xx`.

Working: the same gNB log lines as for the B210 (`[X300] Radio 1x clock: 184.32 MHz`), no
`U`/`O`/`L`, and on the node no drops on the port (`ip -s link show <port>`).

## split 7.2x: O-RAN fronthaul to an O-RU

The O-RU does the low PHY; the gNB sends and receives frequency-domain IQ in eCPRI frames. Both
ends must agree on: VLAN, eAxC IDs per direction and for PRACH, compression (BFP 9 here),
static or per-message compression header, bandwidth and antennas, MTU 9000, and timing windows
(the gNB's `t1a_*`/`ta4_*` against the O-RU's). Take them from the O-RU vendor's guide or its
OCUDU integration guide (docs.ocudu.org, integrations/radio_units); the values files carry the
the RAN550 and LiteOn examples.

### Timing: PTP

The O-RU and the gNB host must share time: the NIC's PTP hardware clock locked to the fronthaul
grandmaster (`ptp4l`, telecom profile G.8275.1) and the system clock to the PHC (`phc2sys`); the
gNB times every symbol from the system clock. The upstream `linuxptp` chart runs both. Check
`ptp4l` reports an offset of a few tens of nanoseconds before starting the gNB.

### DPDK through SR-IOV (values-split7_2-dpdk.yaml)

The production shape: the gNB gets a VF of the fronthaul NIC, bound to `vfio-pci`, from the
SR-IOV network device plugin, and drives it with DPDK as a non-root process.

1. VFs on the fronthaul port, bound to `vfio-pci`, advertised by the SR-IOV device plugin as
   `sriovConfig.extendedResourceName` ([sriov-setup.md](sriov-setup.md)). Per the O-RU guide,
   VF trust on, spoof checking off, and the VLAN as needed.
2. 1 GiB hugepages reserved at boot, here 4 ([hugepages.md](hugepages.md)).
3. kubelet `static` CPU manager policy; containerd `device_ownership_from_security_context =
   true`, so the non-root gNB can open `/dev/vfio/*` ([security.md](security.md)).
4. PTP as above.

The entrypoint writes the VF's PCI address into `network_interface`, its MAC into `du_mac_addr`,
and the pod's exclusive cores into `hal.eal_args`.

### Kernel interface (values-split7_2-socket.yaml)

Raw Ethernet sockets on a host interface: no SR-IOV, hugepages or vfio, any NIC. The kernel's
per-packet cost limits it to light carriers (one cell of 20-40 MHz with few antennas). The pod
uses `hostNetwork` and runs as root with `NET_RAW` and `NET_ADMIN`. Two things to know:

- The kernel delivers VLAN-tagged frames to the gNB with the tag removed, as the gNB expects.
- The gNB's raw sockets bind to the interface with `SO_BINDTODEVICE`, which Linux does not
  apply to packet sockets: the gNB receives eCPRI frames from every interface of the host. It
  discards frames for other MAC addresses, but keep one fronthaul per host in this mode.

### Checking a split 7.2 cell

```bash
kubectl exec deploy/gnb-tossi-ran -- grep -a "OFH sector#0 metrics" /var/log/tossi-ran/gnb.log | tail -1
kubectl exec deploy/gnb-tossi-ran -- grep -a "OFH timing metrics" /var/log/tossi-ran/gnb.log | tail -1
```

Working: `rx_on_time` close to `rx_total` and `rx_late`, `nof_missed_uplink_symbols`,
`nof_missed_prach_occasions` near 0; `nof_corrupted_msg=0`; the timing worker's
`nof_skipped_symbols=0`. Late or missed counts with an on-time O-RU point at the host (real
time, PTP) or at mismatched `t1a`/`ta4` windows. Corrupt or dropped PRACH messages point at a
mismatch of eAxC, compression or compression header.

### Test without an O-RU: the RU emulator (values-split7_2-ru-emulator.yaml)

`tossi-ran-ru-emulator` plays the O-RU: it checks the gNB's downlink C-plane and U-plane against its
reception windows, answers uplink C-plane with U-plane, and answers PRACH C-plane with a real
format B4 preamble (root 1, preamble 0) for the gNB to detect. On one node the "cable" is a veth
pair:

```bash
sudo tools/ofh-veth.sh up        # ofh-du <-> ofh-ru, MTU 9000, fixed MACs
helm install ru charts/tossi-ran-ru-emulator
helm install gnb charts/tossi-ran -f charts/tossi-ran/values-split7_2-ru-emulator.yaml \
  --set network.bindAddress=<node address facing the core>
tools/k8s-split72-test.sh -t 60
```

The test passes on: N2 up and cell started; no corrupt frames at either end; downlink C/U-plane,
uplink C-plane and uplink U-plane all flowing; the preamble detected on at least 90% of PRACH
occasions and answered with a RAR. Msg3 then fails (`msg3_nok`), as the emulator sends no real
UE data. Fronthaul timing is reported but not judged.

Result (2026-11-02, OCUDU-RAN dev_26_10, 20 MHz 1x1, 60 s): PASS; 5936 of 6000
PRACH occasions detected, RAR for each; about 3400 downlink U-plane packets a second, no corrupt
frames at either end.
Settings the test found necessary, now in the values files:

- PRACH on its own eAxC (4): the gNB numbers C-plane messages per eAxC, so PRACH sharing eAxC 0
  with PUSCH mixes two sequences the O-RU checks separately.
- `enable_ul_static_compr_hdr: false`: the emulator sends a compression header in each uplink
  section; with `true` the gNB reads the PRACH IQ two bytes off and detects nothing.
- `expert_execution.threads.ofh.enable_busy_waiting: true` (test profile only): see below.

Emulator-side counts that do not indicate a gNB fault: `RX_SEQ_ERR_PRACH` (the emulator, on the
same host, also receives its own PRACH frames through the shared socket behaviour described
above), and uplink U-plane counted as early by the gNB (the emulator answers before air time).

### Why bare metal

On the test host, which has no real-time timers, a real-time thread asking to sleep 1 µs sleeps
140-180 µs on average and up to several milliseconds (measured with `nanosleep` under
`SCHED_FIFO`), whatever the load. The gNB's fronthaul threads idle in such sleeps, so there about
20% of downlink packets reach the emulator late and the gNB's symbol clock skips symbols; busy waiting in the timing
worker (the test profile's setting) brought the late share down from about 30% to 11-20%, but
cannot help the other threads.
Functionally everything works, as the test shows; for a real O-RU, whose windows are strict,
use bare metal.
