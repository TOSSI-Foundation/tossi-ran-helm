<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# A node for a real radio: fronthaul VFs, PTP, a USRP's port

Simulated stacks need nothing from the node. A split 7.2x gNB needs the node's SR-IOV VFs made and set up, and PTP
locked. A USRP on SFP (X310, N310, X410) needs a port on its network. You used to do this by hand before every deploy
(a script for the VFs, ptp4l and phc2sys in a tmux). The deploy agent now does it:

- **Check** (Deploy, a stack's Check): reports what the node is missing. What a deploy can set up becomes a *prepare*
  item. What it cannot (hardware, cabling, a VF in use) blocks.
- **Deploy**: sets the node up first, starts PTP if nothing serves it, and waits for PTP to lock (up to 180 s,
  `TOSSI_RAN_PTP_WAIT`). Then it installs the gNB.

Everything runs from images and Helm. `nodeprep.py` in `tossi-ran-host` runs in a short privileged pod on the node.
PTP runs from `charts/tossi-ptp` (release `tossi-ptp-<node>`). The settings are in the stack's site values file
(`SITE_VALUES`), so the same code works on any server: only the site file describes the hardware.

## The site values

The VFs come from the gNB config already in the file. Each `ru_ofh` cell's `network_interface` is a VF's PCI
address, and its `du_mac_addr` is that VF's MAC. Two blocks say the rest:

```yaml
fronthaul:
  # pf: ens3f1        # the port (name or PCI address); empty: the port the cells' VF belongs to
  count: 2            # VFs made on the port (at least one per cell)
  vlan: 564           # tagged by the port: the O-RU's C/U-plane VLAN (leave it out when ru_ofh tags itself)
  qos: 0
  spoofchk: false
  trust: null         # true / false, or null to leave it
  mtu: 1500           # the port and its VFs
  rings: 8160         # ethtool -G rx/tx (optional)
  driver: vfio-pci    # the VFs' driver
ptp:
  # interface: ens3f1 # empty: the fronthaul port
  max_offset_ns: 100  # locked: SLAVE and |offset| at most this
  profile:            # merged into charts/tossi-ptp's G.8275.1 profile (any ptp4l.conf [global] option)
    ptp_dst_mac: "01:1B:19:00:00:00"
  # config: |         # or a whole ptp4l.conf of your own
  # phc2sys: {enabled: true, args: ""}
```

### Intel E810 / X710 (`examples/liteon`)

The VFs go to DPDK through `vfio-pci`, so the kernel needs the IOMMU (`intel_iommu=on iommu=pt`). The check
blocks without it. Use the block above.

### NVIDIA ConnectX (Aerial, or DPDK's mlx5)

The VFs stay on `mlx5_core`: DPDK's mlx5 driver runs over the kernel driver, not vfio-pci. Use jumbo frames and
trusted VFs:

```yaml
fronthaul:
  count: 2
  vlan: 564
  spoofchk: false
  trust: true
  mtu: 9600
  driver: mlx5_core
```

### USRP over SFP

Stacks with `usrp` in their needs take the USRP's address from `USRP_ARGS` (or the values file's `device_args`
`addr=`). The check finds the node's port on that network, its MTU (9000 for the USRP's 8000-byte frames), and the
UHD socket buffers (`net.core.rmem_max` / `wmem_max` at 33554432).

With no port on the USRP's network, the deploy tries each free port: physical, down, no address, no VFs, not in a
bond. It gives each one an address in the USRP's /24, keeps the one that reaches the USRP, and puts the others back
as they were. To skip the probing, name the port:

```yaml
usrp:
  iface: ens6f0np0
  host_cidr: 192.168.20.1/24   # default: the USRP's /24, .1 (or .2 when the USRP is .1)
  mtu: 9000
```

## What it never does

- **Remake VFs in use.** It never remakes or changes a VF that a process holds (its VFIO group or RDMA device is
  open): that blocks with the process named.
- **Remove VFs.** It only adds VFs when there are too few.
- **Start a second ptp4l.** It never starts one on a port that already has one, whoever started it. That ptp4l is
  checked instead (`pmc`, in its own domain).
- **Start a second phc2sys.** When one already runs, `tossi-ptp` runs without its own.
- **Stop PTP with a stack.** Stopping a stack leaves PTP running: other stacks on the node use it. Remove it with
  `helm uninstall tossi-ptp-<node>`.

What it sets up is not kept across a reboot (sysfs, `ip link`). The next deploy sets it up again.

## Checking a node by hand

```bash
docker run --rm --privileged --net host --pid host docker.io/adityagairola23/tossi-ran-host:0.1.2 \
  python3 /usr/local/bin/nodeprep.py check '{"fronthaul": {"vfs": [{"pci": "0000:51:11.0"}], "vlan": 564, "driver": "vfio-pci"}, "ptp": {}}'
```

`check` changes nothing. `apply` sets up what `check` reports as fixable.
