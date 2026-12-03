# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

"""The RAN namespace: python3 agent/test_namespace.py"""
import json
import re
import os
import subprocess
import tempfile

os.environ["TOSSI_RAN_VAR"] = tempfile.mkdtemp()
import ran_agent as r  # noqa: E402

r.target = lambda: "ctx"
assert r.NS == "tossi-ran"
calls = []
rows = [{"name": "du", "namespace": "default", "chart": "tossi-ran-du-0.1.0"},          # ours, left by an older agent
        {"name": "cu", "namespace": "tossi-ran", "chart": "tossi-ran-cu-0.1.0"},        # already where it belongs
        {"name": "du", "namespace": "team-x", "chart": "someone-else-1.0.0"},           # not ours: never touched
        {"name": "tossi-ptp-node1", "namespace": "default", "chart": "tossi-ptp-0.1.0"}]


def fake(argv, timeout=60, stdin=None):
    calls.append(argv)
    if argv[:1] == ["helm"]:
        return 0, json.dumps(rows), ""
    if argv[-2:] == ["namespace", "tossi-ran"] and "create" in argv:
        return 1, "", 'Error from server (AlreadyExists): namespaces "tossi-ran" already exists'
    return 0, "", ""


r.run = fake
# every kubectl call names the RAN namespace (a -n later on the line still wins: kubectl keeps the last value)
r.k("get", "pods")
assert calls[-1] == ["kubectl", "--context", "ctx", "--namespace", "tossi-ran", "get", "pods"]
# an existing namespace is fine
assert r.ensure_ns() == ""
# only this agent's own releases outside the RAN namespace are moved
assert r.elsewhere(["cu", "du"]) == [("du", "default")]
assert r.elsewhere(["tossi-ptp-node1"]) == [("tossi-ptp-node1", "default")]
# the scripts' kubectl and helm use the namespace too
assert 'kubectl --context "$CTX" --namespace "$NS"' in r.PREAMBLE and 'HELM_NAMESPACE="$NS"' in r.PREAMBLE
fakebin = tempfile.mkdtemp()
with open(f"{fakebin}/kubectl", "w") as f:
    f.write('#!/bin/sh\necho "$@"\n')
os.chmod(f"{fakebin}/kubectl", 0o755)
out = subprocess.run(["bash", "-c", r.PREAMBLE + 'kubectl get pods; echo "helm ns=$HELM_NAMESPACE"'],
                     env={"PATH": f"{fakebin}:/usr/bin:/bin", "CTX": "ctx", "NS": "tossi-ran"}, capture_output=True, text=True).stdout
assert "--context ctx --namespace tossi-ran get pods" in out and "helm ns=tossi-ran" in out, out
# a name that is no namespace is refused at start
p = subprocess.run(["python3", "-c", "import ran_agent"], env={**os.environ, "TOSSI_RAN_NAMESPACE": "Bad_NS"},
                   cwd=os.path.dirname(os.path.abspath(__file__)), capture_output=True, text=True)
assert p.returncode != 0 and "not a Kubernetes namespace name" in p.stderr, p.stderr[-300:]
print("ok namespace")

# TossiCore is recognised by its name, with or without a dash or space; an Aether core is the same kind
assert r._profile("TossiCore AMF") == "tossicore" and r._profile("TOSSI core on server 3") == "tossicore"
assert r._profile("aether-5gc") == "tossicore" and r._profile("OAI CN5G") == "oai-cn5g" and r._profile("x") == "custom"
assert r.PATH_SWITCH["tossicore"] and set(r.PROFILES) == {"oai-cn5g", "tossicore", "open5gs", "custom"}
assert re.fullmatch(r.FREE["CORE_PROFILE"], "tossicore")
print("ok tossicore profile")

# PTP: someone else's ptp4l or phc2sys (any port, any way it was started) means the deploy starts no second PTP
theirs = {"ptp4l": [{"pid": 11, "comm": "ptp4l", "ifaces": ["enp175s0f1"]}], "phc2sys": [{"pid": 12, "comm": "phc2sys", "ifaces": []}]}
assert r.ptp_others(theirs, ours=False) == ["ptp4l (pid 11 on enp175s0f1)", "phc2sys (pid 12)"]
assert r.ptp_others({"ptp4l": [], "phc2sys": [{"pid": 12, "comm": "phc2sys", "ifaces": []}]}, ours=False) == ["phc2sys (pid 12)"]
assert r.ptp_others(theirs, ours=True) == [] and r.ptp_others({}, ours=False) == []
# stop: our PTP goes with the last RAN of ours, never before, and nobody else's release is touched
rows = [{"name": "tossi-ptp-node1", "namespace": "tossi-ran", "chart": "tossi-ptp-0.1.0"},
        {"name": "cu", "namespace": "tossi-ran", "chart": "tossi-ran-cu-0.1.0"},
        {"name": "du", "namespace": "tossi-ran", "chart": "tossi-ran-du-0.1.0"},
        {"name": "amf", "namespace": "tossi-core", "chart": "amf-1.0.0"}]
assert r.ptp_unused(rows, ["cu", "du"]) == [("tossi-ptp-node1", "tossi-ran")]
assert r.ptp_unused(rows + [{"name": "isac-live", "namespace": "tossi-ran", "chart": "tossi-ran-rfsim-testbed-0.3.0"}], ["cu", "du"]) == []
assert r.ptp_unused([x for x in rows if not x["name"].startswith("tossi-ptp")], ["cu", "du"]) == []
print("ok ptp ownership")

# the ISAC service's Secret: its token is made once and then kept; it always deploys through this agent
first = r.isac_secret({}, "192.0.2.10:8096", "agent-token")
assert len(first["TOSSI_ISAC_SIM_TOKEN"]) == 64 and first["TOSSI_RAN_DEPLOY_URL"] == "http://192.0.2.10:8096"
assert first["TOSSI_RAN_DEPLOY_TOKEN"] == "agent-token"
again = r.isac_secret(first, "192.0.2.10:8096", "agent-token")
assert again["TOSSI_ISAC_SIM_TOKEN"] == first["TOSSI_ISAC_SIM_TOKEN"]
assert "isac-service" in r.STACKS["isac-live-sim"]["needs"]
print("ok isac service")

# a run's settings never wipe the SIMs and core Connect saved; the Configs page (replace) sends the whole list
r.put_settings(r.STACKS["isac-live-sim"], {"UE_IMSI_BASE": "9000005000", "AMF": "192.0.2.1"}, replace=True)
r.put_settings(r.STACKS["isac-live-sim"], {"LIVE_CHANNEL": "192.0.2.9:5566", "ISAC_RX": "192.0.2.9"})
got = r.saved()["isac-live-sim"]
assert got == {"UE_IMSI_BASE": "9000005000", "AMF": "192.0.2.1", "LIVE_CHANNEL": "192.0.2.9:5566", "ISAC_RX": "192.0.2.9"}, got
r.put_settings(r.STACKS["isac-live-sim"], {"AMF": ""})
assert "AMF" not in r.saved()["isac-live-sim"] and r.saved()["isac-live-sim"]["UE_IMSI_BASE"] == "9000005000"
r.put_settings(r.STACKS["isac-live-sim"], {"DNN": "internet"}, replace=True)
assert r.saved()["isac-live-sim"] == {"DNN": "internet"}
print("ok settings merge")

# a cluster whose API refuses (Kubernetes not started after a restart: three 2026-11-27) is said plainly, with what comes next
what, fix = r.cluster_down("cannot read the cluster: The connection to the server 192.168.1.113:6443 was refused - did you specify the right host or port?")
assert what.startswith("Kubernetes on 192.168.1.113 is not running") and "port 6443" in what and "TOSSI ANAF starts it" in fix
assert r.cluster_down("cannot read the cluster: x509: certificate signed by unknown authority")[1].startswith("point the agent")
print("ok cluster down")

# the agent changes a stack's own file itself (approved), never "edit it yourself": one exact match, the old file kept
import pathlib as _pl, tempfile as _tf  # noqa: E402
_d = _pl.Path(_tf.mkdtemp()); _f = _d / "du.yaml"; _f.write_text("hal:\n  eal_args: --lcores (0-1)@(0,2,4)\n")
_saved = {}
_real = (r.settings_of, r.files_of, r.stack_file)
r.settings_of = lambda s, *a: ({}, None)
r.files_of = lambda s, d: [{"path": str(_f), "exists": True}]
r.stack_file = lambda s, m, p, c: (_saved.update(p=p, c=c) or (200, {"backup": "b"}))
out = r.t_edit_stack_file({"stack": "isac-live-sim", "path": "du.yaml", "find": "(0-1)@(0,2,4)", "replace": "(16-17)@(16,18)"})
assert out["edited"] == str(_f) and "(16-17)@(16,18)" in _saved["c"] and "(0-1)" not in _saved["c"]
for bad in ({"path": "other.yaml", "find": "x", "replace": "y"}, {"path": "du.yaml", "find": "nothere", "replace": "y"}):
    try:
        r.t_edit_stack_file({"stack": "isac-live-sim", **bad}); raise SystemExit("should refuse")
    except ValueError:
        pass
assert r.TOOLS["edit_stack_file"][3]({})          # waits for the operator's approval
r.settings_of, r.files_of, r.stack_file = _real
print("ok edit stack file")
