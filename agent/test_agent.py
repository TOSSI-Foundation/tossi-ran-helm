# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

"""Checks of the deploy agent that need no cluster:  python3 agent/test_agent.py"""
import os
import tempfile

os.environ["TOSSI_RAN_VAR"] = tempfile.mkdtemp()
import ran_agent as r  # noqa: E402

FAKE = {"target": "t", "error": None, "on_node": None, "releases": [], "host_pods": {}, "multus": False, "host_docker": False,
        "nodes": [{"name": "n1", "ready": True, "schedulable": True, "cpu_free": 8.0}],
        "cores": [{"name": "aether-5gc/amf", "amf": "10.1.2.3", "profile": "tossicore", "down": ["upf-0 (CrashLoopBackOff)"], "dn": None},
                  {"name": "docker/oai-amf", "amf": "192.168.70.132", "profile": "oai-cn5g", "down": [], "dn": "192.168.70.135"}]}
r.target = lambda: "t"

# the catalog: every stack has releases and a run line, its knobs exist, its needs are ones check() knows
for s in r.STACKS.values():
    assert r.releases(s) and s["run"].strip(), s["name"]
    assert all(kn in r.KNOBS for kn in s.get("knobs", [])), s["name"]
    assert set(s.get("needs", [])) <= {"core", "hostnet", "ocudu", "logdir", "path-switch", "bind2", "on-node", "ptp", "usb", "site", "usrp", "recordings", "acc100", "gpu", "rfsim", "fronthaul", "isac-service", "aerial"}, s["name"]

# settings: a serving core is preferred, its profile applies, a saved CORE wins
d, core = r.settings_of(r.STACKS["rfsim-gnb"], FAKE)
assert core["name"] == "docker/oai-amf" and d["AMF"] == "192.168.70.132" and d["DNN"] == "oai" and d["SD"] == "" and "UES" not in d
assert r.settings_of(r.STACKS["ue-sim"], FAKE)[0]["UES"] == "1"
r.put_settings(r.STACKS["ntn-ho-inter"], {"CORE": "aether-5gc/amf", "BIND2": "10.1.2.9"})
d, core = r.settings_of(r.STACKS["ntn-ho-inter"], FAKE)
assert d["AMF"] == "10.1.2.3" and d["SD"] == "66051" and d["UE_IMSI_BASE"] == "100000000" and d["BIND2"] == "10.1.2.9"
for bad in ({"UES": "3"}, {"AMF": "1.2.3.4; rm -rf /"}, {"NOPE": "x"}, {"SITE_VALUES": "../../etc/passwd"}):
    try:
        r.put_settings(r.STACKS["ntn-leo"], bad)
        raise AssertionError(f"accepted {bad}")
    except ValueError:
        pass
assert r._redact({"UE_KEY": "abc", "X": 1}) == {"UE_KEY": "set", "X": 1}

# rendered manifests: CPU x replicas, host ports of host-network pods, images; helm test pods left out
m = r.rendered("""
kind: StatefulSet
spec: {replicas: 2, template: {spec: {containers: [{image: ue:1, resources: {requests: {cpu: 500m}}}]}}}
---
kind: Deployment
spec: {template: {spec: {hostNetwork: true, containers: [{image: gnb:1, ports: [{containerPort: 4043}], resources: {requests: {cpu: "2", hugepages-1Gi: 2Gi}}}]}}}
---
kind: Pod
metadata: {annotations: {helm.sh/hook: test}}
spec: {containers: [{image: test:1}]}
""")
assert m["cpu"] == 3.0 and m["host_ports"] == {4043} and m["images"] == {"ue:1", "gnb:1"} and m["res"]["hugepages-1Gi"] == 2 << 30

# the NMS block keeps a PCI address and a MAC as text (YAML 1.1 would make 0000:51:11.0 the number 3071.0)
import yaml  # noqa: E402

cfg = yaml.load("ru: {dpdk: '0000:51:11.0', mac: 00:11:22:33:44:77}", Loader=r.Yaml12)
assert cfg["ru"]["dpdk"] == "0000:51:11.0" and cfg["ru"]["mac"] == "00:11:22:33:44:77"

# a change waits for approval, a read does not
assert r.TOOLS["run_action"][3]({"action": "deploy"}) and not r.TOOLS["run_action"][3]({"action": "check"})
assert r.TOOLS["delete_pod"][3]({}) and not r.TOOLS["check_stack"][3]({})
# the ISAC receiver's options: defaults are the reference map, bad values refused
assert r.viz_saved()["cpi"] == 32 and r.viz_saved()["clutter_rank"] == -1
assert r.viz_check({"cpi": "64", "unfold": "true", "notch": "0.83"}) == {"cpi": 64, "unfold": True, "notch": "0.83"}
for bad in ({"cpi": 2}, {"csi_type": "x"}, {"replay": "../etc/passwd"}, {"nope": 1}, {"notch": "1; rm"}):
    try:
        r.viz_check(bad)
        raise AssertionError(f"accepted {bad}")
    except ValueError:
        pass
# the UE simulator: the UE's radio from a gNB cell, generic over SCS and bandwidth
assert r.ue_radio({"dl_arfcn": 632628, "band": 78, "channel_bandwidth_MHz": 40, "common_scs": 30}) == {
    "UE_NUMEROLOGY": "1", "UE_BAND": "78", "UE_FREQ": "3489420000", "UE_PRB": "106", "UE_SSB": "42"}
assert r.ue_radio({"dl_arfcn": 368500, "band": 3, "channel_bandwidth_MHz": 20, "common_scs": 15}) == {
    "UE_NUMEROLOGY": "0", "UE_BAND": "3", "UE_FREQ": "1842500000", "UE_PRB": "106"}
# an SMF's words for "no UPF", across cores
for line in ("[smf_app] [warning] UPF selection failed", "ERROR: No associated UPF", "PFCP association setup timeout"):
    assert next(c for c, rx in r.SMF_CAUSES if r.re.search(rx, line, r.re.I)) == "upf", line
assert r.TOOLS["restart_core_nf"][3]({}) and not r.TOOLS["diagnose_ues"][3]({})
# a core given by its AMF address is external: its profile is CORE_PROFILE, not a found core's
r.put_settings(r.STACKS["rfsim-ho"], {"AMF": "10.9.9.9", "CORE_PROFILE": "tossicore", "BIND2": "10.9.9.8"})
d, core = r.settings_of(r.STACKS["rfsim-ho"], FAKE)
assert core["name"] == "custom" and core["profile"] == "tossicore" and d["AMF"] == "10.9.9.9" and d["DNN"] == "internet"
# a core named by a gNB config: TOSSI core from configs/ntn/tossi_core.yml's shape
import pathlib  # noqa: E402
cfgp = r.OCUDU / "configs" / "ntn" / "tossi_core.yml"
if cfgp.is_file():
    c = r.core_of_config(str(cfgp))
    assert c["AMF"] == "192.168.1.113" and c["CORE_PROFILE"] == "tossicore" and c["SD"] == "66051" and c["DNN"] == "internet", c
    out = r.use_core({"config": str(cfgp)})
    d, core = r.settings_of(r.STACKS["rfsim-gnb"], FAKE)
    assert d["AMF"] == "192.168.1.113" and core["profile"] == "tossicore" and d["UE_IMSI_BASE"] == "100000000", (d, core)
    r.use_core({"reset": True})
    assert r.settings_of(r.STACKS["rfsim-gnb"], FAKE)[0]["AMF"] == "192.168.70.132"
assert r.TOOLS["use_core"][3]({})
# the IMSIs the UEs send, and the base for a first IMSI the core has
assert r.ue_imsis({"UES": "3", "UE_IMSI_BASE": "100000000", "PLMN": "00101"}) == ["001010100000001", "001010100000002", "001010100000003"]
assert r.imsi_base("001010100000101", "00101") == "100000100"
assert r.ue_imsis({"UES": "1", "UE_IMSI_BASE": r.imsi_base("001010100000101", "00101"), "PLMN": "00101"}) == ["001010100000101"]
for bad in ("00101010000010", "999990100000101", "001010000000000"):
    try:
        r.imsi_base(bad, "00101")
        raise AssertionError(bad)
    except ValueError:
        pass
# the UE Config tab: defaults vs own values, secrets never sent, "" resets
r.env = lambda fresh=False: {**FAKE, "rfsim": []}
c = r.put_ue_config({"FIRST_IMSI": "001010100000101", "UES": "3", "DNN": "internet", "UE_KEY": "0" * 32})
f = {x["key"]: x for g in c["groups"] for x in g["fields"]}
assert c["imsis"][0] == "001010100000101" and f["FIRST_IMSI"]["own"] and f["UE_KEY"]["value"] == "set" and f["DNN"]["own"]
c = r.put_ue_config({"DNN": "", "FIRST_IMSI": ""})
f = {x["key"]: x for g in c["groups"] for x in g["fields"]}
assert not f["DNN"]["own"] and not f["FIRST_IMSI"]["own"] and f["UES"]["value"] == "3"
for bad in ({"NOPE": "1"}, {"UE_KEY": "xyz"}, {"FIRST_IMSI": "123"}):
    try:
        r.put_ue_config(bad)
        raise AssertionError(bad)
    except ValueError:
        pass
# the handover test's UE uses the UE simulator's SIMs
r.put_settings(r.STACKS["ue-sim"], {"UE_IMSI_BASE": "100000100", "DNN": "internet"})
d = r.settings_of(r.STACKS["rfsim-ho"], FAKE)[0]
assert d["UE_IMSI_BASE"] == "100000100" and d["DNN"] == "internet"
# a node whose runtime holds an image with no name left (kubelet reports "names": null) still renders
nv = r.node_view({"metadata": {"name": "n1"}, "spec": {}, "status": {"images": [{"names": None}, {"names": ["a/b:1"]}],
                  "addresses": None, "conditions": None}}, [], set())
assert nv["images"] == ["a/b:1"] and nv["ips"] == []
print("ok")
# every install carries the OCUDU-RAN files the stacks use (ocudu/): each stack's configs and the LEO tracker script
miss = [c for s in r.STACKS.values() for c in s.get("cfgs", []) if not (r.H / "ocudu/configs" / c).is_file()]
assert not miss and (r.H / "ocudu/scripts/leo_tracker.py").is_file(), miss
print("ok")

# ---- AI-RAN (ai-ran-*, AI studio) ----
import json  # noqa: E402
from pathlib import Path  # noqa: E402

for n in ("ai-ran-bsr", "ai-ran-csi", "ai-ran-mcs"):
    s = r.STACKS[n]
    m = s["ml"]
    assert m["prefix"] and m["feature"] and "collect" in m["modes"] and m["models"], n
    assert all({"variant", "file", "path_key", "train"} <= set(x) and "{IN}" in x["train"] and "{OUT}" in x["train"] for x in m["models"]), n
assert "shadow" not in r.STACKS["ai-ran-mcs"]["ml"]["modes"]
out = pathlib.Path(tempfile.mkdtemp())
je = {"OUT": str(out), "REL": "ai-bsr", "HOSTNET": "1"}
# collect: the feature's block, datasets into the DU's log folder (the NMS keeps them), remote control and JSON metrics
note = r.ml_values(r.STACKS["ai-ran-bsr"], {"ML_MODE": "collect"}, je)
du = __import__("yaml").safe_load((out / "ml.yaml").read_text())["du"]
b = du["configOverlay"]["bsr_ml"]
assert b["dataset_logging"]["output_dir"].startswith("/var/log/tossi-ran/") and b["actuation"]["enabled"] is False and b["inference"]["enabled"] is False
assert du["configOverlay"]["remote_control"]["enabled"] and du["configOverlay"]["metrics"]["enable_json"] and "extraVolumes" not in du
assert du["configOverlay"]["cell_cfg"]["mac_cell_group"]["bsr_cfg"]["periodic_bsr_timer"] == 40
# no shadow for ML UL MCS; an unknown model is refused
for st, d_ in (("ai-ran-mcs", {"ML_MODE": "shadow"}), ("ai-ran-bsr", {"ML_MODE": "shadow", "MODEL": "20260101-000000-abcd"})):
    try:
        r.ml_values(r.STACKS[st], d_, je)
        raise AssertionError(st)
    except ValueError:
        pass
# a model: its path in the block, a ConfigMap volume not named *config* (the NMS reads the DU config from that one)
mid = "20261115-101500-a1b2"
md = r.ML / "models" / mid
md.mkdir(parents=True)
(md / "csi_gru.model").write_text("{}")
(md / "meta.json").write_text(json.dumps({"id": mid, "stack": "ai-ran-csi", "feature": "csi_ml", "variant": "gru", "file": "csi_gru.model"}))
r.ml_values(r.STACKS["ai-ran-csi"], {"ML_MODE": "shadow", "MODEL": mid}, {**je, "REL": "ai-csi"})
du = __import__("yaml").safe_load((out / "ml.yaml").read_text())["du"]
inf = du["configOverlay"]["csi_ml"]["inference"]
assert inf["gru_model_path"] == "/etc/tossi-ran/ml/csi_gru.model" and inf["model_type"] == "gru" and inf["apply_to_mcs"] is False
assert du["extraVolumes"][0]["configMap"]["name"] == "ai-csi-ml-model" and "config" not in du["extraVolumes"][0]["name"]
assert du["podAnnotations"]["tossi.org/ml-model"] == mid      # CSI loads its model at start: a new one restarts the DU
try:
    r.ml_values(r.STACKS["ai-ran-bsr"], {"ML_MODE": "shadow", "MODEL": mid}, je)   # a CSI model on the BSR stack
    raise AssertionError("feature mismatch accepted")
except ValueError:
    pass
# training: only this feature's datasets of the data lake, numeric options the trainer takes, the GPU only on a GPU node
runs = Path(tempfile.mkdtemp())
run = runs / "ai-bsr" / "2026-11-15T09-20-01Z_ai-bsr-du-0"
run.mkdir(parents=True)
(run / "var__log__tossi-ran__ml__bsr_ml_dataset_1.csv").write_text("a,b\n" + "1,2\n" * 250)
(run / "var__log__tossi-ran__ml__ul_mcs_dataset_1.csv").write_text("a\n1\n")
(runs / "x.csv").write_text("a\n1\n")
r.RUNS_DIR = str(runs)
ds = "run:ai-bsr/2026-11-15T09-20-01Z_ai-bsr-du-0/var__log__tossi-ran__ml__bsr_ml_dataset_1.csv"
gpu_node = {"name": "g1", "ready": True, "schedulable": True, "cpu_free": 4.0, "devices": {"nvidia.com/gpu": 1}}
cpu_node = {"name": "c1", "ready": True, "schedulable": True, "cpu_free": 16.0, "devices": {}}
r.env = lambda fresh=False: {**FAKE, "nodes": [gpu_node, cpu_node]}
p = r.train_plan(r.STACKS["ai-ran-bsr"], {"datasets": [ds], "params": {"window-size": 20}})
assert p["rows"] == 250 and p["node"] == "c1" and not p["gpu"] and p["cmd"].endswith("--window-size 20") and "/work/in/0-bsr_ml_dataset_1.csv" in p["cmd"]
assert "nvidia.com/gpu" not in r.train_job_manifest("j", p)["spec"]["template"]["spec"]["containers"][0]["resources"]["limits"]
for bad in ({"datasets": ["run:../x.csv"]}, {"datasets": ["run:ai-bsr/../../x.csv"]}, {"datasets": ["sim:a/b.csv"]},
            {"datasets": [ds.replace("bsr_ml_dataset", "ul_mcs_dataset")]}, {"datasets": []},
            {"datasets": [ds], "params": {"window-size": "20; rm -rf /"}}, {"datasets": [ds], "params": {"nope": 1}},
            {"datasets": [ds], "variant": "gru"}):
    try:
        r.train_plan(r.STACKS["ai-ran-bsr"], bad)
        raise AssertionError(f"accepted {bad}")
    except ValueError:
        pass
r.ML_IMAGE_CUDA = "x/ml:cuda"
(runs / "ai-csi" / "r").mkdir(parents=True)
(runs / "ai-csi" / "r" / "csi_ml_dataset_1.csv").write_text("a\n" + "1\n" * 250)
p = r.train_plan(r.STACKS["ai-ran-csi"], {"datasets": ["run:ai-csi/r/csi_ml_dataset_1.csv"], "variant": "gru"})
assert p["node"] == "g1" and p["gpu"] and p["image"] == "x/ml:cuda"
assert r.train_job_manifest("j", p)["spec"]["template"]["spec"]["containers"][0]["resources"]["limits"]["nvidia.com/gpu"] == 1
# a model's row floor is checked before any job: 153 rows never train an MCS model (it needs 1000 first transmissions)
(runs / "ai-mcs" / "r").mkdir(parents=True)
(runs / "ai-mcs" / "r" / "ul_mcs_dataset_1.csv").write_text("a\n" + "1\n" * 153)
try:
    r.train_plan(r.STACKS["ai-ran-mcs"], {"datasets": ["run:ai-mcs/r/ul_mcs_dataset_1.csv"]})
    raise AssertionError("153 rows accepted for the MCS model")
except ValueError as e:
    assert "at least 1000 rows" in str(e) and "have 153" in str(e), e
# a lower --min-samples lowers the floor with it
(runs / "ai-bsr" / "small").mkdir(parents=True)
(runs / "ai-bsr" / "small" / "bsr_ml_dataset_2.csv").write_text("a,b\n" + "1,2\n" * 60)
small = "run:ai-bsr/small/bsr_ml_dataset_2.csv"
assert r.train_plan(r.STACKS["ai-ran-bsr"], {"datasets": [small], "params": {"min-samples": 50}})["rows"] == 60
try:
    r.train_plan(r.STACKS["ai-ran-bsr"], {"datasets": [small]})
    raise AssertionError("60 rows accepted with the default 200 floor")
except ValueError:
    pass
# the trainer's numbers: the model's held-out metrics and the zero-order-hold baseline
mm, bb = r.train_metrics("  GRU : MAE=0.412 CQI  MSE=0.9 CQI\n  ZOH : MAE=0.530 CQI\nheld-out x: AUC=0.91 Brier=0.07 train=10 test=5")
assert mm["MAE"] == 0.412 and mm["AUC"] == 0.91 and "train" not in mm and bb["ZOH MAE"] == 0.53
# benchmarks: 2-12 results, exactly one the model
ok = {"stack": "ai-ran-csi", "model": mid, "metric": "MAE", "results": [{"name": "GRU", "value": 0.4, "model": True}, {"name": "ZOH", "value": 0.5, "model": False}]}
assert r.record_benchmark(ok)["results"][0]["model"]
for bad in ({**ok, "results": ok["results"][:1]}, {**ok, "results": [{**x, "model": True} for x in ok["results"]]},
            {**ok, "stack": "rfsim-gnb"}, {**ok, "results": [{"name": "a", "value": "x", "model": True}, {"name": "b", "value": 1}]}):
    try:
        r.record_benchmark(bad)
        raise AssertionError(bad)
    except ValueError:
        pass
# the ML agent: training, the ML mode and deploys wait for the operator; reading does not
ap = {n: t[3] for n, t in r.ML_TOOLS.items()}
assert ap["train_model"]({}) and ap["set_ml_mode"]({}) and ap["run_ai_action"]({"action": "deploy"})
assert not ap["run_ai_action"]({"action": "check"}) and not ap["data_lake"]({}) and not ap["models"]({}) and not ap["record_benchmark"]({})
# the check renders a prep that writes into $OUT (it was emptied by the >/dev/null after it)
import subprocess  # noqa: E402
o = Path(tempfile.mkdtemp())
subprocess.run(["bash", "-c", "{ " + 'echo hi > "$OUT/x"' + "\n} >/dev/null"], env={"OUT": str(o), "PATH": "/usr/bin:/bin"}, check=True)
assert (o / "x").read_text() == "hi\n"
# an integral float option is passed as an int (argparse type=int refuses "20.0")
r.ML_IMAGE_CUDA = ""
assert r.train_plan(r.STACKS["ai-ran-bsr"], {"datasets": [ds], "params": {"window-size": 20.0}})["cmd"].endswith("--window-size 20")
# the Job's script: the trainer's whole output is in train.out before .rc appears, with the trainer's exit code
w = Path(tempfile.mkdtemp())
(w / "work" / "in").mkdir(parents=True); (w / "work" / "out").mkdir(); (w / "work" / "in" / ".ready").touch(); (w / "work" / "out" / ".taken").touch()
sc = r.train_job_manifest("j", {**p, "cmd": "echo 'held-out x: MAE=1.5'; exit 3"})["spec"]["template"]["spec"]["containers"][0]["command"][2]
subprocess.run(["sh", "-c", sc.replace("/work", str(w / "work")).replace("/opt/ocudu", str(w))], check=True, timeout=20)
assert (w / "work" / "out" / ".rc").read_text().strip() == "3" and "MAE=1.5" in (w / "work" / "out" / "train.out").read_text()
# one job per kind: a training job never blocks a deploy or a stop, but a second training job waits
work, r._work = r._work, lambda j, s: None
try:
    assert r.start(r.STACKS["ai-ran-bsr"], "train")[0] == 200 and r.start(r.STACKS["ai-ran-bsr"], "stop")[0] == 200
    assert r.start(r.STACKS["ai-ran-csi"], "train")[0] == 409 and r.start(r.STACKS["ai-ran-csi"], "deploy")[0] == 409
finally:
    r._work = work
    for j in r.JOBS[:2]:
        j.state = "ok"
print("ok ai-ran")

# ---- the node's side of a real radio: the spec from the site values, the check's verdict, the deploy's setup ----
sp = r.host_spec(r.STACKS["split72-gnb"], r.settings_of(r.STACKS["split72-gnb"], FAKE)[0])
assert sp["fronthaul"]["vfs"] == [{"pci": "0000:51:11.0", "mac": "00:11:22:33:44:77"}], sp
assert sp["fronthaul"]["vlan"] == 564 and sp["fronthaul"]["driver"] == "vfio-pci" and sp["ptp"]["interface"] is None
assert r.host_spec(r.STACKS["rfsim-gnb"], r.settings_of(r.STACKS["rfsim-gnb"], FAKE)[0]) == {}
assert r.host_spec(r.STACKS["split8-x310-gnb"], r.settings_of(r.STACKS["split8-x310-gnb"], FAKE)[0])["usrp"]["addr"] == "192.168.40.2"
assert r.ptp_release("Node_1.lab") == "tossi-ptp-node-1-lab"
# the check: a VF to fix and PTP to start are prepare items, hardware missing blocks
answers = []
r.nodeprep = lambda node, action, spec: answers.pop(0)
probs, prep = [], []
answers.append({"ptp": {"interface": "ens3f1", "serving": False, "phc2sys": []}, "issues": [
    {"part": "fronthaul", "level": "warn", "fixable": True, "text": "VF 0 of ens3f1: vlan 0 -> 564", "fix": ""},
    {"part": "fronthaul", "level": "warn", "fixable": False, "text": "ens3f1 has no link", "fix": "cable"},
    {"part": "ptp", "level": "warn", "fixable": True, "text": "no ptp4l on ens3f1", "fix": ""}]})
rp = {"needs": {}}
r.host_checks(r.STACKS["split72-gnb"], r.settings_of(r.STACKS["split72-gnb"], FAKE)[0], "n1", rp,
              lambda t, f="": probs.append(("block", t)), lambda t, f="": probs.append(("warn", t)), prep)
assert probs == [("warn", "ens3f1 has no link")] and len(prep) == 2 and "tossi-ptp-n1" in prep[1] and "+ phc2sys" in prep[1], (probs, prep)
answers.append({"issues": [{"part": "fronthaul", "level": "block", "fixable": False, "text": "no SR-IOV port has VF x", "fix": ""}]})
probs.clear()
r.host_checks(r.STACKS["split72-gnb"], r.settings_of(r.STACKS["split72-gnb"], FAKE)[0], "n1", {"needs": {}},
              lambda t, f="": probs.append(("block", t)), lambda t, f="": probs.append(("warn", t)), [])
assert probs == [("block", "no SR-IOV port has VF x")]


# the deploy: the VFs set up, PTP started (phc2sys too: none runs), then waited for until it locks
class FakeJob:
    cancelled = False

    def __init__(self):
        self.lines, self.cmds = [], []

    def log(self, t):
        self.lines.append(t)

    def sh(self, cmd, je):
        self.cmds.append(cmd)
        return True


jb = FakeJob()
answers[:] = [{"done": ["ip link set ens3f1 vf 0 vlan 564"], "issues": []},
              {"ptp": {"serving": True, "locked": False, "state": "UNCALIBRATED"}},
              {"ptp": {"serving": True, "locked": True, "state": "SLAVE", "offset_ns": 3}}]
r.time.sleep = lambda s_: None
out = pathlib.Path(tempfile.mkdtemp())
assert r.host_prep(jb, r.STACKS["split72-gnb"], r.settings_of(r.STACKS["split72-gnb"], FAKE)[0], {"node": "n1", "needs": {"host": {
    "issues": [{"part": "fronthaul", "fixable": True, "level": "warn", "text": "VF 0 vlan"}],
    "ptp": {"interface": "ens3f1", "serving": False, "phc2sys": []}}}}, {"OUT": str(out)})
assert any("tossi-ptp-n1" in c and "interface=ens3f1" in c and "phc2sys.enabled=true" in c for c in jb.cmds), jb.cmds
assert "01:1B:19:00:00:00" in (out / "ptp.yaml").read_text() and any("PTP locked" in x for x in jb.lines)
# PTP that never locks fails the deploy, after PTP_WAIT
jb, r.PTP_WAIT = FakeJob(), 0
answers[:] = [{"ptp": {"serving": True, "locked": False, "state": "LISTENING"}}]
assert not r.host_prep(jb, r.STACKS["split72-gnb"], r.settings_of(r.STACKS["split72-gnb"], FAKE)[0],
                       {"node": "n1", "needs": {"host": {"issues": [], "ptp": {"interface": "ens3f1", "serving": True}}}}, {"OUT": str(out)})
assert not jb.cmds and any("did not lock" in x for x in jb.lines)

# the site's values written for another server: the deploy uses a copy with THIS node's fronthaul port and VFs
st = r.STACKS["split72-gnb"]
dd = dict(r.settings_of(st, FAKE)[0])
orig = (r.H / dd["SITE_VALUES"]).read_text()
found = {"pf": "enp175s0f1", "pci": "0000:af:00.1", "how": "this server's own units run PTP and VFs on it", "from": "",
         "vfs": {"0000:51:11.0": "0000:af:02.0"}}
said = r.site_for_node(st, dd, {"needs": {"host": {"fronthaul": {"found": found}}}})
copy = (r.H / dd["SITE_VALUES"]).read_text()
assert dd["SITE_VALUES"] == ".site-run/split72-gnb.yaml" and "enp175s0f1" in said and "0000:51:11.0 -> 0000:af:02.0" in said, said
assert "0000:51:11.0" not in copy and "network_interface: '0000:af:02.0'" in copy and "-a 0000:af:02.0" in copy   # the cells and DPDK's -a
assert (r.H / r.settings_of(st, FAKE)[0]["SITE_VALUES"]).read_text() == orig                                       # the site's own file is kept
assert r.host_spec(st, dd)["fronthaul"]["vfs"] == [{"pci": "0000:af:02.0", "mac": "00:11:22:33:44:77"}]              # the node is set up with them
dd2 = dict(r.settings_of(st, FAKE)[0])
assert r.site_for_node(st, dd2, {"needs": {"host": {"fronthaul": {"found": None}}}}) == "" and dd2["SITE_VALUES"] == r.settings_of(st, FAKE)[0]["SITE_VALUES"]
# the radio on this node: its MAC as the node heard it, the DU MAC from this server's radio record (11-24: a site file
# with another server's radio MACs gave no cell)
r.RADIOS = r.VAR / "radios-test.json"
r.RADIOS.unlink(missing_ok=True)
dd3 = dict(r.settings_of(st, FAKE)[0])
heard = {"needs": {"host": {"fronthaul": {"found": None, "radio": {"ru_macs": ["e8:c7:4f:1e:c7:4c"]}}}}, "node": "n3"}
said = r.site_for_node(st, dd3, heard)
copy = (r.H / dd3["SITE_VALUES"]).read_text()
assert "RU MAC e8:c7:4f:1e:c7:4d -> e8:c7:4f:1e:c7:4c (heard from the radio)" in said, said
assert "e8:c7:4f:1e:c7:4c" in copy and "e8:c7:4f:1e:c7:4d" not in copy and "00:11:22:33:44:77" in copy   # no record: DU kept
r.set_radio("n3", du_mac="00:11:22:33:44:55")
dd4 = dict(r.settings_of(st, FAKE)[0])
said = r.site_for_node(st, dd4, heard)
copy = (r.H / dd4["SITE_VALUES"]).read_text()
assert "DU MAC 00:11:22:33:44:77 -> 00:11:22:33:44:55" in said and "00:11:22:33:44:77" not in copy, said
assert r.host_spec(st, dd4)["fronthaul"]["vfs"][0]["mac"] == "00:11:22:33:44:55"                      # the VF gets it too
w = r.radio_warnings({**heard, "node": "n9"}, r.site_values(st, dict(r.settings_of(st, FAKE)[0])))
assert any("no radio record" in x for x in w) and any("deploy uses e8:c7:4f:1e:c7:4c" in x for x in w), w
try:
    r.set_radio("n3", du_mac="not-a-mac")
    raise AssertionError("a bad MAC was kept")
except ValueError:
    pass
assert r.api("GET", "/api/deploy/radios", {}, {})[1]["radios"]["t/n3"] == {"du_mac": "00:11:22:33:44:55"}
r.RADIOS.unlink(missing_ok=True)
import shutil  # noqa: E402
shutil.rmtree(r.H / ".site-run", ignore_errors=True)
print("ok host")


# N3 on the core's server (field report 12-10): the UPF's access network read from its pod, BIND chosen and checked on it
_upf = {"metadata": {"namespace": "tossi-core", "name": "upf-0", "annotations": {"k8s.v1.cni.cncf.io/networks":
        '[{"name": "access-net", "interface": "access", "ips": ["192.168.232.3/24"]}, {"name": "core-net", "interface": "core", "ips": ["192.168.230.3/24"]}]'}},
        "spec": {"initContainers": [{"name": "bess-init", "command": ["sh", "-xec", "ip route replace 172.20.0.0/16 via 192.168.232.1; "
                 "ip route replace 192.168.232.1/32 via 192.168.232.1; ip route replace 192.0.2.117/32 via 192.168.232.1;"]}], "containers": []}}
_n3 = r.upf_n3([_upf])
assert _n3 == {"subnets": ["192.168.232.0/24"], "hosts": ["172.20.0.0/16", "192.0.2.117/32", "192.168.232.1/32"]}, _n3
assert r.n3_reaches("172.20.5.9", _n3)                                                   # in the RAN subnet BESS routes
# BESS's real start command: the core-side default and the host's own /32 via a variable are not N3
_bess = {**_upf, "spec": {"initContainers": [{"name": "bess-init", "command": ["sh", "-xec",
         "podgw=$(ip -4 route show default | head -1 | cut -d\" \" -f3); ip route replace 172.20.0.0/16 via 192.168.232.1; "
         "ip route replace default via 192.168.230.1 metric 110; ip route replace 198.51.100.14 via $podgw; "
         "ip route replace 192.168.232.1/32 via 192.168.232.1;"]}], "containers": []}}
assert r.upf_n3([_bess])["hosts"] == ["172.20.0.0/16", "192.168.232.1/32"], r.upf_n3([_bess])
assert not r.n3_reaches("198.51.100.14", r.upf_n3([_bess]))                              # the management address: dropped
# the eUPF: the RAN subnet via the access gateway; the UE pool's default in table 100 is not N3
_eupf = {"metadata": {"namespace": "tossi-core", "name": "eupf-0", "annotations": {"k8s.v1.cni.cncf.io/networks":
         '[{"name": "eupf-access-net", "interface": "access", "ips": ["192.168.252.3/24"]}, {"name": "eupf-core-net", "interface": "core", "ips": ["192.168.250.3/24"]}]'}},
         "spec": {"containers": [{"name": "eupf", "command": ["sh", "-c",
                  "ip route replace 10.20.0.0/16 via 192.168.252.1 dev access\n    ip route replace default via 192.168.250.1 dev core table 100\n"]}]}}
assert r.upf_n3([_eupf]) == {"subnets": ["192.168.252.0/24"], "hosts": ["10.20.0.0/16"]}, r.upf_n3([_eupf])
assert r.n3_reaches("10.20.1.7", r.upf_n3([_eupf])) and not r.n3_reaches("192.168.250.9", r.upf_n3([_eupf]))
assert r.n3_reaches("192.168.232.1", _n3) and r.n3_reaches("192.0.2.117", _n3)          # on its network / routed to another server
assert not r.n3_reaches("198.51.100.14", _n3)                                            # the management address: dropped
assert r.addr_on(["198.51.100.14/24", "192.168.232.1/24", "10.42.0.1/32"], _n3["subnets"]) == "192.168.232.1"
assert r.addr_on(["198.51.100.14/24"], _n3["subnets"]) == ""                              # a gNB on another server: the old rule
assert r.upf_n3([{"metadata": {"namespace": "x", "name": "amf"}, "spec": {"containers": []}}]) == {}   # no access network: nothing assumed
_r = r.re.findall(r"^\d+:\s+(\S+)\s+inet (\d+\.\d+\.\d+\.\d+/\d+)", "2: eno1    inet 198.51.100.14/24 brd x\n9: access    inet 192.168.232.1/24 scope global access", r.re.M)
assert _r == [("eno1", "198.51.100.14/24"), ("access", "192.168.232.1/24")], _r          # what node_addrs reads from `ip -o -4 addr`
print("N3 bind checks ok")


# CPUs in the site values checked against the node's (field report 12-10: "Invalid CPU core selected '1'")
_site = r"eal_args: --lcores (0-1)@(0,2,4) -a 0000:51:11.0\n  main_pool_cpus: 1,3,5,7,9,11,13\n  nb_cpus: 4"
assert r.site_cpus(_site) == {0, 1, 2, 3, 4, 5, 7, 9, 11, 13}, r.site_cpus(_site)
assert r.site_cpus("--lcores 0@16,1@18 x\n main_pool_cpus: '17,19'") == {16, 17, 18, 19}
assert r.cpu_list("16-39") == set(range(16, 40)) and r.cpu_list("0-1,8") == {0, 1, 8}
assert r.site_cpus("rx_cpu: 14\n  timing_cpu: 8\n  nof_cpus: 4\n  num_cpus: 6") == {14, 8}          # xFAPI's single CPUs; counts are not CPUs
assert r.cpu_ranges({16, 17, 18, 20, 22, 23}) == "16-18,20,22-23"
assert not r.site_cpus(_site) <= r.cpu_list("16-39")        # the report's host: refused before the deploy
assert r.site_cpus("--lcores (0-1)@(16,18,20)\n main_pool_cpus: 17,19,21") <= r.cpu_list("16-39")   # its fix: accepted
print("CPU checks ok")
