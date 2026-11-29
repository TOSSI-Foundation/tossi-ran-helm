#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
"""A node's side of a real radio, checked and set up: the Open Fronthaul SR-IOV VFs of a split 7.2x gNB, the PTP that
times it, the NIC of a USRP on SFP. The TOSSI RAN deploy agent runs it in a privileged, host-network, host-PID pod on
the node (image tossi-ran-host), with a JSON spec it reads from the stack's site values; nothing here names a server.

    nodeprep.py check '<spec>'     the state and every issue, as JSON (changes nothing)
    nodeprep.py apply '<spec>'     fixes what can be fixed, then the check's JSON

spec (every part optional):
    {"fronthaul": {"pf": "ens3f1" | "0000:51:00.1" | null (found from the VFs),
                   "vfs": [{"pci": "0000:51:11.0", "mac": "00:11:22:33:44:77"}, ...],   the site config's cells
                   "count": 2, "vlan": 564, "qos": 0, "spoofchk": false, "trust": true | null,
                   "mtu": 1500, "rings": 8160 | null, "driver": "vfio-pci" | "mlx5_core" | "iavf" ...},
     "ptp": {"interface": "ens3f1", "max_offset_ns": 100},
     "usrp": {"addr": "192.168.20.2", "iface": null, "host_cidr": null, "mtu": 9000}}

An issue: {"part", "level": "block" | "warn", "text", "fix", "fixable"}. A fixable one is what apply changes.
"""
from __future__ import annotations

import ipaddress
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

NET = Path("/sys/class/net")
PCI = Path("/sys/bus/pci/devices")
DRIVERS = Path("/sys/bus/pci/drivers")
UHD_BUF = 33554432          # UHD's advice for net.core.rmem_max / wmem_max (X3xx, N3xx, X4xx over 10/100 GbE)


def sh(*cmd: str, check: bool = False) -> tuple[int, str]:
    p = subprocess.run(list(cmd), capture_output=True, text=True)
    out = (p.stdout + p.stderr).strip()
    if check and p.returncode:
        raise RuntimeError(f"{' '.join(cmd)}: {out}")
    return p.returncode, out


def host(*cmd: str, check: bool = False) -> tuple[int, str]:
    """A command in the host's mount namespace (its modprobe and its /lib/modules): needs hostPID and privileged."""
    return sh("nsenter", "-t", "1", "-m", "--", *cmd, check=check)


def rd(p: Path, default: str = "") -> str:
    try:
        return p.read_text().strip()
    except OSError:
        return default


def wr(p: Path, v: str):
    p.write_text(v)


# ---- PCI arithmetic: where a PF's VFs land (the PCIe SR-IOV capability: routing ID + offset + i * stride) ----------

def bdf_to_rid(bdf: str) -> tuple[str, int]:
    dom, bus, devfn = bdf.rsplit(":", 2)[0], *bdf.rsplit(":", 2)[1:]
    dev, fn = devfn.split(".")
    return dom, (int(bus, 16) << 8) | (int(dev, 16) << 3) | int(fn, 16)


def rid_to_bdf(dom: str, rid: int) -> str:
    return f"{dom}:{rid >> 8 & 0xff:02x}:{rid >> 3 & 0x1f:02x}.{rid & 7:x}"


def vf_bdf(pf_bdf: str, offset: int, stride: int, i: int) -> str:
    dom, rid = bdf_to_rid(pf_bdf)
    return rid_to_bdf(dom, rid + offset + i * stride)


# ---- what the node has -------------------------------------------------------------------------------------------

def netdev_of(pci: str) -> str | None:
    d = PCI / pci / "net"
    names = sorted(x.name for x in d.iterdir()) if d.is_dir() else []
    return names[0] if names else None


def pf_info(name: str) -> dict | None:
    dev = NET / name / "device"
    if not dev.exists():
        return None
    pci = dev.resolve().name
    return {"name": name, "pci": pci, "driver": Path(os.path.realpath(dev / "driver")).name if (dev / "driver").exists() else None,
            "total": int(rd(dev / "sriov_totalvfs", "0") or 0), "num": int(rd(dev / "sriov_numvfs", "0") or 0),
            "offset": int(rd(dev / "sriov_offset", "0") or 0), "stride": int(rd(dev / "sriov_stride", "1") or 1),
            "mtu": int(rd(NET / name / "mtu", "0") or 0), "up": "UP" in sh("ip", "link", "show", name)[1].split(">")[0],
            "carrier": rd(NET / name / "carrier", "0") == "1"}


def named_pf(fh: dict) -> dict | None:
    """The PF the site's values name (by name or PCI address), or the one whose VFs the site's VF addresses are; None when
    neither is on this node (values written for another server)."""
    want = fh.get("pf")
    if want:
        name = want if (NET / want).exists() else netdev_of(want) if (PCI / want).exists() else None
        return pf_info(name) if name else None
    vfs = [v["pci"] for v in fh.get("vfs", []) if v.get("pci")]
    if not vfs:
        return None
    phys = PCI / vfs[0] / "physfn"
    if phys.exists():
        name = netdev_of(phys.resolve().name)
        if name:
            return pf_info(name)
    for n in sorted(NET.iterdir()):
        info = pf_info(n.name)
        if not info or not info["total"] or (NET / n.name / "device" / "physfn").exists():
            continue
        if vfs[0] in {vf_bdf(info["pci"], info["offset"], info["stride"], i) for i in range(info["total"])}:
            return info
    return None


# ---- the fronthaul port of THIS node, when the site's values name one that is not here ----------------------------
# Nothing is typed by a person: the port is the one that hears the radio's side (PTP from the grandmaster or the
# switch, eCPRI from the O-RU), else the one this server's own systemd units run PTP on or make VFs on (whoever wrote
# them). Listening is a read (a raw socket): no port is changed by a check.
ETH_PTP, ETH_ECPRI, ETH_VLAN, ETH_IP = 0x88F7, 0xAEFE, 0x8100, 0x0800
LISTEN_S = float(os.environ.get("NODEPREP_LISTEN_S") or 3)


def frame_kind(fr: bytes) -> str | None:
    """'PTP' (L2, or UDP 319/320), 'eCPRI', or None for any other Ethernet frame."""
    if len(fr) < 14:
        return None
    et, off = int.from_bytes(fr[12:14], "big"), 14
    if et == ETH_VLAN and len(fr) >= 18:
        et, off = int.from_bytes(fr[16:18], "big"), 18
    if et == ETH_PTP:
        return "PTP"
    if et == ETH_ECPRI:
        return "eCPRI"
    if et == ETH_IP and len(fr) >= off + 24 and fr[off + 9] == 17:
        ihl = (fr[off] & 0x0F) * 4
        if len(fr) >= off + ihl + 4 and int.from_bytes(fr[off + ihl + 2:off + ihl + 4], "big") in (319, 320):
            return "PTP"
    return None


def heard(name: str, secs: float = LISTEN_S) -> set[str]:
    """What a port receives in `secs` of PTP and eCPRI (a raw socket on it: listening changes nothing)."""
    import select
    import socket
    got: set[str] = set()
    try:
        sock = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(0x0003))
        sock.bind((name, 0))
    except (OSError, AttributeError):
        return got
    end = time.time() + secs
    try:
        while time.time() < end and len(got) < 2:
            r, _, _ = select.select([sock], [], [], max(0.0, end - time.time()))
            if not r:
                break
            k = frame_kind(sock.recv(128))
            if k:
                got.add(k)
    finally:
        sock.close()
    return got


# PTP messages a clock CLIENT sends (Delay_Req 1, Pdelay_Req 2): their sender is the radio, not the grandmaster
PTP_CLIENT_TYPES = (1, 2)


def _mac(b: bytes) -> str:
    return ":".join(f"{x:02x}" for x in b)


def radio_sender(fr: bytes) -> str | None:
    """The sender MAC of a frame only a radio sends to this port: eCPRI, or a PTP Delay_Req / Pdelay_Req (L2 PTP)."""
    if len(fr) < 15 or fr[6] & 1:                    # a multicast or broadcast SOURCE is not a station
        return None
    et, off = int.from_bytes(fr[12:14], "big"), 14
    if et == ETH_VLAN and len(fr) >= 19:
        et, off = int.from_bytes(fr[16:18], "big"), 18
    if et == ETH_ECPRI:
        return _mac(fr[6:12])
    if et == ETH_PTP and len(fr) > off and (fr[off] & 0x0F) in PTP_CLIENT_TYPES:
        return _mac(fr[6:12])
    return None


def radio_macs(name: str, secs: float = LISTEN_S) -> list[str]:
    """The MACs of the radios heard on a port in `secs` (listening changes nothing): the port's own VFs never count."""
    import select
    import socket
    own = {rd(NET / name / "address").lower()} | {v["mac"] for v in vf_state(name).values() if v.get("mac")}
    got: set[str] = set()
    try:
        sock = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(0x0003))
        sock.bind((name, 0))
    except (OSError, AttributeError):
        return []
    end = time.time() + secs
    try:
        while time.time() < end:
            r, _, _ = select.select([sock], [], [], max(0.0, end - time.time()))
            if not r:
                break
            m = radio_sender(sock.recv(128))
            if m and m not in own:
                got.add(m)
    finally:
        sock.close()
    return sorted(got)


UNIT_PTP = re.compile(r"\bptp4l\b[^\n]*?\s-i\s+([\w.-]+)")
UNIT_PHC = re.compile(r"\bphc2sys\b[^\n]*?\s-s\s+([\w.-]+)")
UNIT_VFS = re.compile(r"/sys/class/net/([\w.-]+)/device/sriov_numvfs")


def recorded_ports(text: str, ports: set[str] = frozenset()) -> dict[str, set[str]]:
    """{port: {"PTP", "VFs"}} from this server's unit files and helper scripts, as host_units() reads them ("@@F <path>"
    before each file). A file that writes sriov_numvfs through a variable makes VFs on the port its name or text names."""
    out: dict[str, set[str]] = {}
    for block in re.split(r"(?m)^@@F ", text):
        path, _, body = block.partition("\n") if block.startswith("/") else ("", "", block)
        for rx, what in ((UNIT_PTP, "PTP"), (UNIT_PHC, "PTP"), (UNIT_VFS, "VFs")):
            for name in rx.findall(body):
                out.setdefault(name, set()).add(what)
        if "sriov_numvfs" in body and not UNIT_VFS.search(body):
            for name in ports:
                if re.search(rf"(?<![A-Za-z0-9]){re.escape(name)}(?![A-Za-z0-9_])(?!\.\d)", path + "\n" + body):
                    out.setdefault(name, set()).add("VFs")
    return out


def host_units() -> str:
    """This server's own systemd units and the scripts beside them that run PTP or make VFs: "@@F <path>" then the file's
    text (read in the host's mount namespace; grep -I skips binaries: /usr/local/bin holds programs)."""
    return host("sh", "-c", "for f in $(grep -rIlsE 'ptp4l|phc2sys|sriov_numvfs' /etc/systemd/system /usr/local/sbin /usr/local/bin "
                            "2>/dev/null | head -200); do echo \"@@F $f\"; head -c 20000 \"$f\"; echo; done")[1]


def has_ipv4(name: str) -> bool:
    return "inet " in sh("ip", "-o", "-4", "addr", "show", name)[1]


def candidates() -> list[dict]:
    """The node's SR-IOV ports a fronthaul can be on: physical, not a VF, not in a bond or bridge, no IPv4 address."""
    out = []
    for n in sorted(NET.iterdir()):
        info = pf_info(n.name)
        if not info or not info["total"] or (NET / n.name / "device" / "physfn").exists() or (NET / n.name / "master").exists():
            continue
        if not has_ipv4(n.name):
            out.append(info)
    return out


def discover_pf() -> tuple[dict | None, str]:
    """(the fronthaul PF of this node, why it is that one) or (None, why none is): heard first, then recorded."""
    cands = candidates()
    if not cands:
        return None, "this node has no SR-IOV port without an address"
    live = {p["name"]: heard(p["name"]) for p in cands if p["up"] and p["carrier"]}
    live = {k: v for k, v in live.items() if v}
    if len(live) == 1:
        name, what = next(iter(live.items()))
        return pf_info(name), f"it receives {' and '.join(sorted(what))} frames (the radio's side)"
    if len(live) > 1:
        return None, "several ports receive PTP or fronthaul frames (" + ", ".join(f"{k}: {'+'.join(sorted(v))}" for k, v in sorted(live.items())) + ")"
    names = {p["name"] for p in cands}
    rec = {k: v for k, v in recorded_ports(host_units(), names).items() if k in names}
    both = [k for k, v in rec.items() if v >= {"PTP", "VFs"}]
    pick = both if len(both) == 1 else list(rec) if len(rec) == 1 else []
    if pick:
        return pf_info(pick[0]), f"this server's own units run {' and '.join(sorted(rec[pick[0]]))} on it"
    seen = ", ".join(f"{p['name']} ({p['pci']}, link {'up' if p['carrier'] else 'down'})" for p in cands)
    if rec:
        return None, f"this server's units name several ports ({', '.join(sorted(rec))}) and none receives PTP or fronthaul frames now"
    return None, f"no port receives PTP or fronthaul frames and no unit here names one: is the radio (or its switch) cabled and on? ports: {seen}"


def vf_map(pf: dict, vfs: list[dict]) -> dict[str, str]:
    """The site's VF addresses -> this PF's VFs, in the cells' order (cell 1 -> VF 0, cell 2 -> VF 1 ...)."""
    out: dict[str, str] = {}
    for v in vfs:
        if v.get("pci") and v["pci"] not in out:
            out[v["pci"]] = vf_bdf(pf["pci"], pf["offset"], pf["stride"], len(out))
    return out


def find_pf(fh: dict) -> tuple[dict | None, str, str]:
    """(the PF, why not found, how it was found when the site's values name none of this node)."""
    pf = named_pf(fh)
    if pf:
        return pf, "", ""
    if not fh.get("pf") and not [v for v in fh.get("vfs", []) if v.get("pci")]:
        return None, "the site names no VF (ru_ofh cells network_interface) and no fronthaul pf", ""
    found, why = discover_pf()
    if not found:
        site = fh.get("pf") or fh["vfs"][0]["pci"]
        return None, f"the site's fronthaul ({site}) is not on this node, and its own fronthaul port was not found: {why}", ""
    return found, "", why


def vf_state(pf: str) -> dict[int, dict]:
    rc, out = sh("ip", "-j", "link", "show", pf)
    if rc:
        return {}
    out_ = {}
    for v in (json.loads(out)[0].get("vfinfo_list") or []):
        vl = v.get("vlan_list") or []
        out_[v["vf"]] = {"mac": (v.get("address") or "").lower(), "vlan": vl[0].get("vlan", 0) if vl else 0,
                         "qos": vl[0].get("qos", 0) if vl else 0, "spoofchk": v.get("spoofchk"), "trust": v.get("trust")}
    return out_


def driver_of(pci: str) -> str | None:
    d = PCI / pci / "driver"
    return Path(os.path.realpath(d)).name if d.exists() else None


def users_of(pci: str) -> list[str]:
    """Processes holding the VF: its VFIO group (DPDK over vfio-pci) or its RDMA device (DPDK over mlx5)."""
    want = set()
    grp = PCI / pci / "iommu_group"
    if grp.exists():
        want.add(f"/dev/vfio/{grp.resolve().name}")
    ib = PCI / pci / "infiniband_verbs"
    if ib.is_dir():
        want |= {f"/dev/infiniband/{x.name}" for x in ib.iterdir()}
    if not want:
        return []
    who = []
    for p in Path("/proc").iterdir():
        if not p.name.isdigit():
            continue
        try:
            if any(os.readlink(f) in want for f in (p / "fd").iterdir()):
                who.append(f"{p.name} {rd(p / 'comm')}")
        except OSError:
            continue
    return who


# ---- the fronthaul VFs -------------------------------------------------------------------------------------------

def fronthaul(fh: dict, fix: bool, log: list) -> dict:
    issues: list = []

    def issue(level, text, fix_="", fixable=False):
        issues.append({"part": "fronthaul", "level": level, "text": text, "fix": fix_, "fixable": fixable})

    pf, why, how = find_pf(fh)
    if not pf:
        issue("block", why, "cable the radio (or its switch) to an SR-IOV port and power it, or set fronthaul pf in the site values")
        return {"issues": issues}
    name = pf["name"]
    found = None
    if how:
        # the site's values were written for another server: this node's own port, its VFs in the cells' order
        vmap = vf_map(pf, fh.get("vfs", []))
        found = {"pf": name, "pci": pf["pci"], "how": how, "from": fh.get("pf") or "", "vfs": vmap}
        fh = {**fh, "pf": name, "vfs": [{**v, "pci": vmap.get(v.get("pci"), v.get("pci"))} for v in fh.get("vfs", [])]}
        issue("warn", f"the fronthaul is {name} ({pf['pci']}): {how}; the DU uses its VFs "
                      + ", ".join(f"{a} -> {b}" for a, b in vmap.items()), "")
    if not pf["total"]:
        issue("block", f"{name} ({pf['pci']}, {pf['driver']}) has no SR-IOV", "enable SR-IOV for the port (BIOS, NIC firmware)")
        return {"pf": pf, "found": found, "issues": issues}
    idx = {}                                   # VF index -> its site entry
    for v in fh.get("vfs", []):
        if not v.get("pci"):
            continue
        i = next((i for i in range(pf["total"]) if vf_bdf(pf["pci"], pf["offset"], pf["stride"], i) == v["pci"]), None)
        if i is None:
            issue("block", f"{v['pci']} is not a VF of {name} ({pf['pci']})", "set the site's network_interface to one of its VFs, or fronthaul pf")
        else:
            idx[i] = v
    count = max([int(fh.get("count") or 0), *(i + 1 for i in idx)] or [0])
    if count > pf["total"]:
        issue("block", f"{name} offers {pf['total']} VFs, the site needs {count}")
    driver = fh.get("driver")
    if driver == "vfio-pci" and not any(Path("/sys/kernel/iommu_groups").iterdir()):
        issue("block", "the IOMMU is off: vfio-pci cannot take the VFs", "boot with intel_iommu=on iommu=pt (AMD: amd_iommu=on)")
    if any(i["level"] == "block" for i in issues):
        return {"pf": pf, "found": found, "issues": issues}

    # the port
    if not pf["up"]:
        issue("warn", f"{name} is down", "", True)
        if fix:
            sh("ip", "link", "set", name, "up", check=True); log.append(f"{name} up")
    mtu = fh.get("mtu")
    if mtu and pf["mtu"] != int(mtu):
        issue("warn", f"{name} MTU {pf['mtu']}, the site wants {mtu}", "", True)
        if fix:
            sh("ip", "link", "set", name, "mtu", str(mtu), check=True); log.append(f"{name} mtu {mtu}")
    rings = fh.get("rings")
    if rings:
        cur, most = ring_sizes(sh("ethtool", "-g", name)[1])
        # never more than the card takes (an X710 takes 4096, an E810 8160): the site's value, else the card's maximum
        want = {k: min(int(rings), most[k]) if most.get(k) else int(rings) for k in ("RX", "TX")}
        if cur and (cur.get("RX") != want["RX"] or cur.get("TX") != want["TX"]):
            capped = f" (the card's maximum: the site wants {rings})" if want["RX"] < int(rings) or want["TX"] < int(rings) else ""
            issue("warn", f"{name} rings RX {cur.get('RX')} TX {cur.get('TX')} -> RX {want['RX']} TX {want['TX']}{capped}", "", True)
            if fix:
                sh("ethtool", "-G", name, "rx", str(want["RX"]), "tx", str(want["TX"]), check=True)
                log.append(f"{name} rings RX {want['RX']} TX {want['TX']}{capped}")
    # the VFs: made only when there are too few (making them again drops every VF of the port)
    if pf["num"] < count:
        busy = [u for i in range(pf["num"]) for u in users_of(vf_bdf(pf["pci"], pf["offset"], pf["stride"], i))]
        issue("block" if busy else "warn", f"{name} has {pf['num']} VFs, the site needs {count}" + (f", and its VFs are in use by {', '.join(busy)}" if busy else ""),
              "stop what uses them first" if busy else "", not busy)
        if fix and not busy:
            dev = NET / name / "device"
            if pf["num"]:
                wr(dev / "sriov_numvfs", "0")
            wr(dev / "sriov_numvfs", str(count))
            log.append(f"{name}: {count} VFs")
            time.sleep(2)
    state = vf_state(name)
    for i, v in sorted(idx.items()):
        pci = vf_bdf(pf["pci"], pf["offset"], pf["stride"], i)
        cur = state.get(i)
        if cur is None:
            continue                                # made just now by the fix, or reported above
        want = {"mac": (v.get("mac") or "").lower() or None, "vlan": fh.get("vlan"), "qos": fh.get("qos"),
                "spoofchk": fh.get("spoofchk", False), "trust": fh.get("trust")}
        diff = {k: w for k, w in want.items() if w is not None and cur.get(k) != w}
        if diff:
            busy = users_of(pci)
            issue("block" if busy else "warn", f"VF {i} of {name} ({pci}): " + ", ".join(f"{k} {cur.get(k)} -> {w}" for k, w in diff.items())
                  + (f"; in use by {', '.join(busy)}" if busy else ""), "stop what uses the VF first" if busy else "", not busy)
            if fix and not busy:
                args = ["ip", "link", "set", name, "vf", str(i)]
                if want["mac"]:
                    args += ["mac", want["mac"]]
                if want["vlan"] is not None:
                    args += ["vlan", str(want["vlan"]), "qos", str(want["qos"] or 0)]
                args += ["spoofchk", "on" if want["spoofchk"] else "off"]
                if want["trust"] is not None:
                    args += ["trust", "on" if want["trust"] else "off"]
                sh(*args, check=True)
                log.append(" ".join(args[3:]))
        if driver and PCI.joinpath(pci).exists() and driver_of(pci) != driver:
            busy = users_of(pci)
            issue("block" if busy else "warn", f"VF {i} ({pci}) is on {driver_of(pci) or 'no driver'}, the site wants {driver}"
                  + (f"; in use by {', '.join(busy)}" if busy else ""), "", not busy)
            if fix and not busy:
                bind(pci, driver)
                log.append(f"{pci} -> {driver}")
        vnet = netdev_of(pci)
        if mtu and vnet and int(rd(NET / vnet / "mtu", "0") or 0) != int(mtu):
            issue("warn", f"VF {i} ({vnet}) MTU {rd(NET / vnet / 'mtu')}, the site wants {mtu}", "", True)
            if fix:
                sh("ip", "link", "set", vnet, "mtu", str(mtu)); log.append(f"{vnet} mtu {mtu}")
    if not pf["carrier"] and pf["up"]:
        issue("warn", f"{name} has no link", "the cable to the O-RU or its switch, and the O-RU's power")
    # the radio on this port, by what it sends (its PTP requests, its eCPRI): the RAN agent puts its MAC in the gNB's
    # config instead of the one the site's values were written with (11-24: another server's radio MAC, no cell)
    ru = radio_macs(name) if pf["up"] and pf["carrier"] else []
    return {"pf": pf, "found": found, "radio": {"ru_macs": ru}, "vfs": {str(i): vf_state(name).get(i) | {"pci": vf_bdf(pf["pci"], pf["offset"], pf["stride"], i),
                                                                 "driver": driver_of(vf_bdf(pf["pci"], pf["offset"], pf["stride"], i))}
                              for i in sorted(idx) if i in vf_state(name)}, "issues": issues}


def ring_sizes(text: str) -> tuple[dict[str, int], dict[str, int]]:
    """`ethtool -g` -> (current, maximum) for RX and TX; {} where it says nothing."""
    head, _, tail = (text or "").partition("Current hardware settings:")
    grab = lambda t: {k: int(v) for k, v in re.findall(r"^(RX|TX):\s+(\d+)\s*$", t, re.M)}   # noqa: E731
    return grab(tail), grab(head)


def bind(pci: str, driver: str):
    if not (DRIVERS / driver).exists():
        host("modprobe", driver.replace("-", "_"), check=True)
    dev = PCI / pci
    if (dev / "driver").exists():
        wr(dev / "driver" / "unbind", pci)
    wr(dev / "driver_override", driver)
    try:
        wr(DRIVERS / driver / "bind", pci)
    except OSError:
        wr(Path("/sys/bus/pci/drivers_probe"), pci)


# ---- PTP ---------------------------------------------------------------------------------------------------------

def in_root(root: str, path: str, hops: int = 20) -> str:
    """`path` as a process with root `root` (/proc/<pid>/root) reads it: an absolute symlink on the way (/var/run ->
    /run) is followed inside that root, not this pod's."""
    parts = [x for x in path.split("/") if x]
    cur = ""
    while parts:
        cur += "/" + parts.pop(0)
        full = root + cur
        if os.path.islink(full) and hops:
            hops -= 1
            t = os.readlink(full)
            base = "" if t.startswith("/") else os.path.dirname(cur)
            parts = [x for x in (base + "/" + t).split("/") if x] + parts
            cur = ""
    return root + cur


def ptp_procs() -> list[dict]:
    out = []
    for p in Path("/proc").iterdir():
        if not p.name.isdigit() or rd(p / "comm") not in ("ptp4l", "phc2sys"):
            continue
        args = rd(p / "cmdline").split("\0")
        ifs = [args[i + 1] for i, a in enumerate(args[:-1]) if a == "-i"]
        cfg = next((args[i + 1] for i, a in enumerate(args[:-1]) if a == "-f"), None)
        uds, dom = "/var/run/ptp4l", "0"
        if cfg:
            path = cfg if cfg.startswith("/") else os.path.join(os.path.realpath(p / "cwd"), cfg)
            text = rd(Path(in_root(f"/proc/{p.name}/root", path)))
            ifs += re.findall(r"^\[([^\]]+)\]", text, re.M)
            m = re.search(r"^\s*uds_address\s+(\S+)", text, re.M)
            uds = m.group(1) if m else uds
            m = re.search(r"^\s*domainNumber\s+(\d+)", text, re.M)
            dom = m.group(1) if m else dom
        dom = next((args[i + 1] for i, a in enumerate(args[:-1]) if a == "--domainNumber"), dom)
        out.append({"pid": int(p.name), "comm": rd(p / "comm"), "ifaces": [i for i in ifs if i != "global"],
                    "uds": in_root(f"/proc/{p.name}/root", uds), "domain": int(dom)})
    return out


def pmc(uds: str, domain: int, *q: str) -> str:
    """ptp4l answers management only in its own domain (G.8275.1: 24), to the client socket's path as it reads it in
    its own mount namespace: the client binds under /proc/<ptp4l>/root/..., a path that names the same file for ptp4l
    (on the host or in a host-PID pod) as for this pod."""
    client = f"{os.path.dirname(uds)}/tossi-pmc.{os.getpid()}"
    try:
        return sh("pmc", "-u", "-b", "0", "-d", str(domain), "-s", uds, "-i", client, *q)[1]
    finally:
        try:
            os.unlink(client)
        except OSError:
            pass


def ptp(spec: dict) -> dict:
    iface = spec.get("interface")
    procs = ptp_procs()
    p4 = [p for p in procs if p["comm"] == "ptp4l"]
    mine = next((p for p in p4 if iface in p["ifaces"]), None)
    rep = {"interface": iface, "ptp4l": p4, "phc2sys": [p for p in procs if p["comm"] == "phc2sys"], "serving": bool(mine), "issues": []}
    timed = [d for d in ("chronyd", "ntpd", "systemd-timesyncd") if any(rd(x / "comm") == d for x in Path("/proc").iterdir() if x.name.isdigit())]
    rep["time_daemons"] = timed
    if not mine:
        rep["issues"].append({"part": "ptp", "level": "warn", "fixable": True,
                              "text": f"no ptp4l on {iface}" + (f" (ptp4l runs on {', '.join(sum((p['ifaces'] for p in p4), []))})" if p4 else ""),
                              "fix": "the deploy starts it (Helm release tossi-ptp)"})
        return rep
    out = pmc(mine["uds"], mine["domain"], "GET PORT_DATA_SET", "GET TIME_STATUS_NP")
    st = re.search(r"portState\s+(\S+)", out)
    off = re.search(r"master_offset\s+(-?\d+)", out)
    gm = re.search(r"gmPresent\s+(\S+)", out)
    rep.update(state=st.group(1) if st else None, offset_ns=int(off.group(1)) if off else None, gm_present=gm.group(1) == "true" if gm else None)
    lim = int(spec.get("max_offset_ns") or 100)
    rep["locked"] = rep["state"] == "SLAVE" and rep["offset_ns"] is not None and abs(rep["offset_ns"]) <= lim
    if not st:
        rep["issues"].append({"part": "ptp", "level": "warn", "fixable": False, "text": f"ptp4l on {iface} does not answer pmc ({out[-120:]})", "fix": ""})
    elif not rep["locked"]:
        rep["issues"].append({"part": "ptp", "level": "warn", "fixable": False,
                              "text": f"PTP on {iface} not locked: {rep['state']}, offset {rep['offset_ns']} ns, grandmaster {'seen' if rep['gm_present'] else 'not seen'}",
                              "fix": "the grandmaster (or the switch's boundary clock) on the fronthaul network, domain and transport of the ptp config"})
    if not rep["phc2sys"]:
        rep["issues"].append({"part": "ptp", "level": "warn", "fixable": False, "text": "no phc2sys: the system clock does not follow PTP",
                              "fix": "the deploy's tossi-ptp runs it when it starts ptp4l; with your own ptp4l, run phc2sys too"})
    if timed and rep["phc2sys"]:
        rep["issues"].append({"part": "ptp", "level": "warn", "fixable": False, "text": f"{', '.join(timed)} also sets the system clock, against phc2sys",
                              "fix": "stop it on the node (timedatectl set-ntp false; systemctl stop chronyd)"})
    return rep


# ---- a USRP over SFP ---------------------------------------------------------------------------------------------

def usrp(u: dict, fix: bool, log: list) -> dict:
    issues: list = []
    addr = u["addr"]
    ip = ipaddress.ip_address(addr)
    net = ipaddress.ip_network(u.get("host_cidr") or f"{addr}/24", strict=False)
    me = u.get("host_cidr") or f"{next(h for h in net.hosts() if h != ip)}/{net.prefixlen}"
    mtu = int(u.get("mtu") or 9000)

    def issue(level, text, fix_="", fixable=False):
        issues.append({"part": "usrp", "level": level, "text": text, "fix": fix_, "fixable": fixable})

    def route():
        out = sh("ip", "-o", "route", "get", addr)[1]
        dev = re.search(r" dev (\S+)", out)
        return (dev.group(1) if dev else None), " via " in out

    def reachable():
        return sh("ping", "-c", "2", "-W", "1", addr)[0] == 0

    dev, via = route()
    if via or not dev:
        cands = [u["iface"]] if u.get("iface") else probe_candidates()
        issue("warn", f"no interface on the USRP's network ({addr})", f"the deploy brings up {cands[0] if len(cands) == 1 else 'the port that reaches it'} with {me}", bool(cands))
        if not cands:
            issue("block", f"no free port to reach the USRP {addr} on", "set usrp iface in the site values (the NIC cabled to the USRP's SFP)")
        if fix:
            for c in cands:
                sh("ip", "link", "set", c, "up"); sh("ip", "addr", "add", me, "dev", c); sh("ip", "link", "set", c, "mtu", str(mtu))
                time.sleep(1)
                if reachable():
                    log.append(f"{c}: {me}, mtu {mtu}, reaches {addr}")
                    break
                if not u.get("iface"):              # a probe that missed: put the port back as it was
                    sh("ip", "addr", "del", me, "dev", c); sh("ip", "link", "set", c, "mtu", "1500"); sh("ip", "link", "set", c, "down")
            dev, via = route()
    if dev and not via:
        if int(rd(NET / dev / "mtu", "0") or 0) < mtu:
            issue("warn", f"{dev} MTU {rd(NET / dev / 'mtu')}: the USRP's 8000-byte frames need {mtu}", "", True)
            if fix:
                sh("ip", "link", "set", dev, "mtu", str(mtu)); log.append(f"{dev} mtu {mtu}")
        if not reachable():
            issue("block", f"the USRP {addr} does not answer on {dev}", "its power, the SFP cable, its address (uhd_find_devices)")
    for k in ("rmem_max", "wmem_max"):
        f = Path(f"/proc/sys/net/core/{k}")
        if int(rd(f, "0") or 0) < UHD_BUF:
            issue("warn", f"net.core.{k} {rd(f)}: UHD wants {UHD_BUF}", "", True)
            if fix:
                wr(f, str(UHD_BUF)); log.append(f"net.core.{k} {UHD_BUF}")
    return {"addr": addr, "dev": dev, "host": me, "issues": issues}


def probe_candidates() -> list[str]:
    """Ports that may be cabled to the USRP: physical, down, no address, no VFs, not a VF, not in a bond or bridge."""
    out = []
    for n in sorted(NET.iterdir()):
        d = n / "device"
        if not d.exists() or (d / "physfn").exists() or (n / "master").exists() or rd(n / "operstate") == "up":
            continue
        if int(rd(d / "sriov_numvfs", "0") or 0) or "inet " in sh("ip", "-o", "addr", "show", n.name)[1]:
            continue
        out.append(n.name)
    return out


def run(cmd: str, spec: dict) -> dict:
    log: list = []
    fix = cmd == "apply"
    rep: dict = {"node": os.uname().nodename}
    if spec.get("fronthaul"):
        rep["fronthaul"] = fronthaul(spec["fronthaul"], fix, log)
        if fix:                                    # what is left after the fixes
            rep["fronthaul"] = fronthaul(spec["fronthaul"], False, log)
    if spec.get("usrp"):
        rep["usrp"] = usrp(spec["usrp"], fix, log)
        if fix:
            rep["usrp"] = usrp(spec["usrp"], False, log)
    if spec.get("ptp"):
        p = dict(spec["ptp"])
        # no interface named: PTP on the fronthaul port (its PHC is the one the VFs share)
        fh_port = ((rep.get("fronthaul") or {}).get("pf") or {}).get("name")
        if p.get("interface") and not (NET / p["interface"]).exists():
            # a port of the server the site's values were written for: PTP runs on this node's fronthaul port
            log.append(f"ptp interface {p['interface']} is not on this node: {fh_port or 'no fronthaul port'} instead")
            p["interface"] = None
        p["interface"] = p.get("interface") or fh_port
        if p["interface"]:
            rep["ptp"] = ptp(p)
        else:
            rep["ptp"] = {"issues": [{"part": "ptp", "level": "block", "fixable": False, "text": "no port to check PTP on",
                                      "fix": "set ptp interface in the site values"}]}
    rep["done"] = log
    rep["issues"] = [i for part in ("fronthaul", "usrp", "ptp") for i in (rep.get(part) or {}).get("issues", [])]
    return rep


if __name__ == "__main__":
    if len(sys.argv) != 3 or sys.argv[1] not in ("check", "apply"):
        sys.exit(__doc__)
    try:
        print(json.dumps(run(sys.argv[1], json.loads(sys.argv[2]))))
    except Exception as e:  # noqa: BLE001 - the agent reads one JSON line whatever happens
        print(json.dumps({"error": f"{type(e).__name__}: {e}", "issues": [{"part": "node", "level": "block", "text": str(e), "fix": "", "fixable": False}]}))
        sys.exit(1)
