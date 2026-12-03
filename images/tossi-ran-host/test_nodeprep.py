# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

# python3 images/tossi-ran-host/test_nodeprep.py : the PCI arithmetic and the parts that need no hardware
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import nodeprep as n  # noqa: E402

# an E810 port 0000:51:00.1 (offset 135, stride 1): VF 0 is 0000:51:11.0, as the kernel names it
assert n.vf_bdf("0000:51:00.1", 135, 1, 0) == "0000:51:11.0"
assert n.vf_bdf("0000:51:00.1", 135, 1, 1) == "0000:51:11.1"
# a ConnectX-5 port 0000:18:00.0 (offset 2, stride 1): 0000:18:00.2; a VF past a device boundary rolls into the next
assert n.vf_bdf("0000:18:00.0", 2, 1, 0) == "0000:18:00.2"
assert n.vf_bdf("0000:18:00.0", 2, 1, 6) == "0000:18:01.0"
assert n.rid_to_bdf(*n.bdf_to_rid("0001:af:1f.7")) == "0001:af:1f.7"
# a path in another root: an absolute symlink is followed inside that root
import os, tempfile  # noqa: E402,E401
r = tempfile.mkdtemp()
os.makedirs(f"{r}/run"); os.symlink("/run", f"{r}/varrun"); open(f"{r}/run/ptp4l", "w").close()
assert n.in_root(r, "/varrun/ptp4l") == f"{r}/run/ptp4l"
# nothing asked: nothing done, no issue
assert n.run("check", {})["issues"] == []
print("ok")

# ---- the fronthaul port of THIS node, when the site's values were written for another server ----
# frames: PTP over L2 (also behind a VLAN tag) and over UDP 319/320, eCPRI, and others
mac = b"\x01\x1b\x19\x00\x00\x00" + b"\x00\x11\x22\x33\x44\x55"
assert n.frame_kind(mac + b"\x88\xf7" + b"\x00" * 40) == "PTP"
assert n.frame_kind(mac + b"\x81\x00\x02\x34" + b"\x88\xf7" + b"\x00" * 40) == "PTP"
assert n.frame_kind(mac + b"\xae\xfe" + b"\x00" * 40) == "eCPRI"
ip_udp = bytes([0x45, 0, 0, 48, 0, 0, 0, 0, 64, 17, 0, 0]) + b"\x0a\x00\x00\x01\x0a\x00\x00\x02" + (320).to_bytes(2, "big") + (319).to_bytes(2, "big") + b"\x00" * 24
assert n.frame_kind(mac + b"\x08\x00" + ip_udp) == "PTP"
assert n.frame_kind(mac + b"\x08\x06" + b"\x00" * 40) is None and n.frame_kind(b"short") is None
# what this server's own units name (whoever wrote them, under any name)
units = """[Service]
ExecStart=/usr/sbin/ptp4l -i enp175s0f1 -f /etc/ptp.cfg -m
ExecStart=/usr/sbin/phc2sys -s enp175s0f1 -w
echo 4 > /sys/class/net/enp175s0f1/device/sriov_numvfs
echo 2 > /sys/class/net/eno9/device/sriov_numvfs
"""
assert n.recorded_ports(units) == {"enp175s0f1": {"PTP", "VFs"}, "eno9": {"VFs"}}
# a script that makes VFs through a variable: the port its file name names (three: tossi-anaf-vfs-enp175s0f1.sh)
three = ("@@F /etc/systemd/system/ptp4l.service\nExecStart=/usr/sbin/ptp4l -i enp24s0f1 -f /etc/ptp4l.conf\n"
         "@@F /etc/systemd/system/tossi-anaf-ptp4l-enp175s0f1.service\nExecStart=/usr/sbin/ptp4l -i enp175s0f1 -2\n"
         "@@F /usr/local/sbin/tossi-anaf-vfs-enp175s0f1.sh\nPF=$1; echo 2 > /sys/class/net/$PF/device/sriov_numvfs\n")
assert n.recorded_ports(three, {"enp24s0f1", "enp175s0f1", "enp175s0f10"}) == {"enp24s0f1": {"PTP"}, "enp175s0f1": {"PTP", "VFs"}}
# the site's VFs onto this PF's, in the cells' order (an E810 port af:00.1, offset 15, stride 1)
pf = {"name": "enp175s0f1", "pci": "0000:af:00.1", "offset": 15, "stride": 1, "total": 64, "up": False, "carrier": False}
assert n.vf_map(pf, [{"pci": "0000:51:11.0"}, {"pci": "0000:51:11.1"}, {"pci": "0000:51:11.0"}, {}]) == {"0000:51:11.0": "0000:af:02.0", "0000:51:11.1": "0000:af:02.1"}


def world(cands, live=None, units_text=""):
    """discover_pf with this node's candidate ports, what each hears, and its units' text (no hardware)."""
    infos = {c["name"]: c for c in cands}
    n.candidates, n.pf_info = (lambda: list(cands)), (lambda name: infos.get(name))
    n.heard = lambda name, secs=0: set((live or {}).get(name, ()))
    n.host_units = lambda: units_text
    return n.discover_pf()


up = lambda name, pci: {"name": name, "pci": pci, "offset": 15, "stride": 1, "total": 64, "up": True, "carrier": True}      # noqa: E731
down = lambda name, pci: {**up(name, pci), "up": False, "carrier": False}                                                    # noqa: E731
# the one port that hears the radio's side wins, over what any unit says
got, why = world([up("enp24s0f0", "0000:18:00.0"), up("enp175s0f1", "0000:af:00.1")], {"enp175s0f1": {"PTP"}}, units.replace("enp175s0f1", "enp24s0f0"))
assert got["name"] == "enp175s0f1" and "receives PTP" in why, (got, why)
# two ports hear it: nothing is guessed
got, why = world([up("a1", "0000:01:00.0"), up("a2", "0000:02:00.0")], {"a1": {"PTP"}, "a2": {"eCPRI"}})
assert got is None and "several ports" in why
# a port that is down cannot be heard (after a power cut): the server's own units name it
got, why = world([up("enp24s0f0", "0000:18:00.0"), down("enp175s0f1", "0000:af:00.1")], {}, units)
assert got["name"] == "enp175s0f1" and "own units run PTP and VFs" in why, (got, why)
# units naming two ports, nothing heard: the one with both PTP and VFs
got, why = world([down("enp175s0f1", "0000:af:00.1"), down("eno9", "0000:62:00.1")], {}, units)
assert got["name"] == "enp175s0f1"
# nothing heard, nothing recorded: the operator is told what to look at, with the ports
got, why = world([down("p1", "0000:01:00.0")], {}, "")
assert got is None and "is the radio (or its switch) cabled and on" in why and "p1 (0000:01:00.0, link down)" in why
got, why = world([], {}, units)
assert got is None and "no SR-IOV port" in why
# find_pf: the site's own port when it is here; else this node's, with how it was found
n.named_pf = lambda fh: None
got, why, how = n.find_pf({"vfs": [{"pci": "0000:51:11.0"}]}) if not world([down("enp175s0f1", "0000:af:00.1")], {}, units)[0] is None else (None, "", "")
assert got["name"] == "enp175s0f1" and not why and "own units" in how, (got, why, how)
n.candidates = lambda: []
got, why, how = n.find_pf({"pf": "ens3f1", "vfs": [{"pci": "0000:51:11.0"}]})
assert got is None and "the site's fronthaul (ens3f1) is not on this node" in why
assert n.find_pf({"vfs": []})[1].startswith("the site names no VF")
# rings: never more than the card takes (X710: 4096)
x710 = "Ring parameters for p:\nPre-set maximums:\nRX:\t\t4096\nRX Mini:\tn/a\nTX:\t\t4096\nCurrent hardware settings:\nRX:\t\t512\nRX Mini:\tn/a\nTX:\t\t512\n"
assert n.ring_sizes(x710) == ({"RX": 512, "TX": 512}, {"RX": 4096, "TX": 4096})
assert n.ring_sizes("") == ({}, {})
print("discovery ok")

# the radio's MAC: the sender of what only a radio sends here (PTP Delay_Req / Pdelay_Req, eCPRI); a grandmaster's
# Sync or Announce, a multicast source and any other frame are not it
ru = bytes.fromhex("e8c74f1ec74c")
ptp_mc = bytes.fromhex("011b19000000")
assert n.radio_sender(ptp_mc + ru + b"\x88\xf7" + b"\x01" + b"\x00" * 40) == "e8:c7:4f:1e:c7:4c"                  # Delay_Req
assert n.radio_sender(ptp_mc + ru + b"\x81\x00\x02\x34\x88\xf7" + b"\x02" + b"\x00" * 40) == "e8:c7:4f:1e:c7:4c"  # Pdelay_Req, VLAN
assert n.radio_sender(bytes(6) + ru + b"\xae\xfe" + b"\x00" * 40) == "e8:c7:4f:1e:c7:4c"                          # eCPRI
assert n.radio_sender(ptp_mc + ru + b"\x88\xf7" + b"\x00" + b"\x00" * 40) is None                                 # Sync: the GM
assert n.radio_sender(ptp_mc + ru + b"\x88\xf7" + b"\x0b" + b"\x00" * 40) is None                                 # Announce
assert n.radio_sender(ptp_mc + ptp_mc + b"\xae\xfe" + b"\x00" * 40) is None                                       # multicast source
assert n.radio_sender(ptp_mc + ru + b"\x08\x00" + b"\x00" * 40) is None
print("ok radio")
