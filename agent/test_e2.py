# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

"""E2 to a Near-RT RIC (e2link.py): python3 agent/test_e2.py"""
import e2link as e

# four's O-RAN SC RIC as kubectl shows it (2026-11-25)
E2T = {"metadata": {"namespace": "ricplt", "name": "service-ricplt-e2term-sctp-alpha",
                    "labels": {"app": "ricplt-e2term-alpha", "release": "r4-e2term"}},
       "spec": {"type": "NodePort", "clusterIP": "10.96.0.9", "selector": {"app": "ricplt-e2term-alpha"},
                "ports": [{"name": "sctp-alpha", "protocol": "SCTP", "port": 36422, "nodePort": 32222}]}}
N2 = {"metadata": {"namespace": "core", "name": "amf"}, "spec": {"clusterIP": "10.96.0.5",
      "ports": [{"protocol": "SCTP", "port": 38412, "nodePort": 30412}]}}
NODE = {"status": {"conditions": [{"type": "Ready", "status": "True"}],
                   "addresses": [{"type": "InternalIP", "address": "192.0.2.14"}, {"type": "Hostname", "address": "four"}]}}


def test_the_e2_termination_is_found_and_an_amf_is_not():
    got = e.endpoints("ctx-four", [E2T, N2], [NODE])
    assert got == [{"name": "ctx-four/ricplt/service-ricplt-e2term-sctp-alpha", "context": "ctx-four", "addr": "192.0.2.14",
                    "port": 32222, "reach": "anywhere", "release": "r4-e2term"}]


def test_a_load_balancer_wins_and_a_cluster_ip_only_serves_its_own_cluster():
    lb = {**E2T, "status": {"loadBalancer": {"ingress": [{"ip": "198.51.100.7"}]}}}
    assert e.endpoints("c", [lb], [NODE])[0][["addr", "port"][0]] == "198.51.100.7"
    assert e.endpoints("c", [lb], [NODE])[0]["port"] == 36422
    ci = {**E2T, "spec": {**E2T["spec"], "type": "ClusterIP", "ports": [{"protocol": "SCTP", "port": 36422}]}}
    only = e.endpoints("c", [ci], [NODE])[0]
    assert (only["addr"], only["reach"]) == ("10.96.0.9", "cluster")
    assert e.pick(only["name"], [only], "other") is None          # a cluster-only RIC is never reached from another
    assert e.pick(only["name"], [only], "c") == only


def test_only_the_ric_the_operator_named_is_picked_never_one_by_itself():
    """2026-11-27: a stack set to 'any RIC' connected by itself to the RIC on another server the operator never chose."""
    far = {"name": "a/ricplt/e2t", "context": "a", "addr": "192.0.2.1", "port": 32222, "reach": "anywhere"}
    near = {"name": "b/ricplt/e2t", "context": "b", "addr": "192.0.2.2", "port": 32222, "reach": "anywhere"}
    assert e.pick("a/ricplt/e2t", [far, near], "b") == far
    assert e.pick("auto", [far, near], "b") is None and e.pick("auto", [far], "b") is None     # never one by itself
    assert e.pick("off", [far], "b") is None and e.pick("gone/ricplt/e2t", [far], "b") is None


def test_each_program_gets_only_its_own_e2_agents():
    ric = {"addr": "192.0.2.14", "port": 32222}
    assert e.overlay("gnb", ric) == {"e2": {"enable_cu_cp_e2": True, "enable_du_e2": True, "enable_cu_up_e2": True,
                                            "addrs": ["192.0.2.14"], "port": 32222, "e2sm_kpm_enabled": True,
                                            "e2sm_rc_enabled": True, "e2sm_ccc_enabled": False}}
    assert set(e.overlay("cu", ric)["e2"]) & {"enable_du_e2"} == set()
    assert [k for k in e.overlay("du", ric)["e2"] if k.startswith("enable_")] == ["enable_du_e2"]
    files = e.values_files(ric)
    assert files["testbed"]["cu"] == files["cu"] and files["gnb"]["configOverlay"]["e2"]["port"] == 32222
    try:
        e.overlay("gnb", {"addr": "x", "port": 50000})
        raise AssertionError("a port OCUDU refuses was accepted")
    except ValueError:
        pass


def test_a_running_stack_connects_once_and_a_ric_that_left_is_no_reason_to_redeploy():
    ric = {"addr": "192.0.2.14", "port": 32222}
    deployed = {"cu": {"configOverlay": {"e2": {"addrs": ["192.0.2.14"], "port": 32222}}}, "du": {}}
    assert e.connected_to(deployed) == ("192.0.2.14", 32222)
    assert e.connected_to({"cu": {"configOverlay": {"metrics": {}}}}) is None
    assert e.decide("auto", ric, None) == "connect"
    assert e.decide("auto", ric, ("192.0.2.14", 32222)) == ""
    assert e.decide("auto", {"addr": "192.0.2.15", "port": 32222}, ("192.0.2.14", 32222)) == "connect"
    assert e.decide("auto", None, ("192.0.2.14", 32222)) == ""
    assert e.decide("off", ric, ("192.0.2.14", 32222)) == "disconnect"
    assert e.decide("off", None, None) == ""



def test_every_testbed_stack_gets_remote_control_for_the_nms_kpis():
    import importlib, os, tempfile, sys
    os.environ.setdefault("TOSSI_RAN_VAR", tempfile.mkdtemp())
    sys.path.insert(0, os.path.dirname(__file__))
    r = importlib.import_module("ran_agent")
    from pathlib import Path
    out = Path(tempfile.mkdtemp())
    isac = r.STACKS["isac-live-sim"]
    assert r.uses_testbed(isac) and not isac.get("ml")
    e = r.job_env(isac, {}, out)
    assert e["MLF"] == f"-f {out / 'kpi.yaml'}"
    import yaml
    rc = yaml.safe_load((out / "kpi.yaml").read_text())["du"]["configOverlay"]["remote_control"]
    assert rc == {"enabled": True, "bind_addr": "0.0.0.0", "port": 8001}
    cu = yaml.safe_load((out / "kpi.yaml").read_text())["cu"]["configOverlay"]["remote_control"]
    assert cu["enabled"] and cu["bind_addr"] == "0.0.0.0"

def test_the_ran_agent_introduces_itself_to_the_master():
    import json, os, sys
    sys.path.insert(0, os.path.dirname(__file__))
    import ran_master as m
    sent = []
    class R:
        def __enter__(self): return self
        def __exit__(self, *a): return False
        def read(self): return b'{"ok": true}'
    os.environ.update(TOSSI_RAN_AGENT_ADDR="192.0.2.9:8096", TOSSI_RAN_MASTER_URL="http://m.test", TOSSI_RAN_MASTER_TOKEN="t")
    assert m.introduce(opener=lambda req, timeout=5: sent.append(req) or R()) == ""
    body = json.loads(sent[0].data)
    assert (body["domain"], body["url"]) == ("ran", "http://192.0.2.9:8096/api/deploy")
    os.environ["TOSSI_RAN_AGENT_ADDR"] = "127.0.0.1:8096"
    assert "loopback" in m.introduce(opener=lambda *a, **k: 1 / 0)



if __name__ == "__main__":
    for n, f in list(globals().items()):
        if n.startswith("test_"):
            f()
            print("ok", n)

