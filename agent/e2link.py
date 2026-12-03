# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

"""E2 between this agent's RAN stacks and a Near-RT RIC.

A RIC is found by its E2 Termination: a Kubernetes Service with an SCTP port that is E2's (36421/36422, or a port,
Service or label naming e2term/e2t), in any cluster this agent's kubeconfig reaches. Its address is what a gNB on
another server can reach: a load balancer or external IP, else a NodePort on the cluster's Ready nodes, else (same
cluster only) the ClusterIP. Nothing about a site or a RIC product is assumed.

A stack's E2 setting: off, auto (the RIC there is, by itself when one appears later) or a RIC's name. The OCUDU
config gets an `e2` section per program: the gNB runs all three E2 agents, the CU the CU-CP and CU-UP ones, the DU
its own (each program refuses the others' switches). The bind address is not written here: OCUDU's default is
127.0.0.1, and the address a pod reaches the RIC from is only known in the pod, so each chart's entrypoint adds the
source address of its route to the RIC (inject_e2_bind).
"""
from __future__ import annotations

import re

E2_PORTS = {36421, 36422}
E2_NAME = re.compile(r"e2-?term|(^|[-_.])e2t([-_.]|$)", re.I)
# the E2 agents of each OCUDU program (the chart that runs it)
AGENTS = {"gnb": ("enable_cu_cp_e2", "enable_du_e2", "enable_cu_up_e2"),
          "cu": ("enable_cu_cp_e2", "enable_cu_up_e2"),
          "du": ("enable_du_e2",)}
# OCUDU's E2 port range (apps/helpers/e2/e2_cli11_schema.cpp)
PORT_RANGE = (20000, 40000)


def _is_e2(svc: dict, port: dict) -> bool:
    if port.get("protocol") != "SCTP":
        return False
    if port.get("port") in E2_PORTS or port.get("targetPort") in E2_PORTS:
        return True
    md = svc.get("metadata", {})
    words = [md.get("name", ""), port.get("name") or ""] + [str(v) for v in (md.get("labels") or {}).values()] \
        + [str(v) for v in (svc.get("spec", {}).get("selector") or {}).values()]
    return any(E2_NAME.search(w) for w in words)


def endpoints(context: str, svcs: list[dict], nodes: list[dict]) -> list[dict]:
    """Every E2 Termination in one cluster, with the address and port a gNB connects to."""
    ready = [a["address"] for n in nodes
             if any(c.get("type") == "Ready" and c.get("status") == "True" for c in n.get("status", {}).get("conditions") or [])
             for a in n.get("status", {}).get("addresses") or [] if a.get("type") == "InternalIP"]
    out = []
    for s in svcs:
        spec, md = s.get("spec", {}), s.get("metadata", {})
        for p in spec.get("ports") or []:
            if not _is_e2(s, p):
                continue
            lb = [i.get("ip") for i in (s.get("status", {}).get("loadBalancer", {}).get("ingress") or []) if i.get("ip")]
            if lb or spec.get("externalIPs"):
                addr, port, reach = (lb or spec["externalIPs"])[0], p["port"], "anywhere"
            elif p.get("nodePort") and ready:
                addr, port, reach = ready[0], p["nodePort"], "anywhere"
            elif spec.get("clusterIP") not in (None, "None"):
                addr, port, reach = spec["clusterIP"], p["port"], "cluster"
            else:
                continue
            labels = md.get("labels") or {}
            out.append({"name": f"{context}/{md.get('namespace')}/{md.get('name')}", "context": context, "addr": addr,
                        "port": int(port), "reach": reach, "release": labels.get("release") or labels.get("app.kubernetes.io/instance") or ""})
    return out


def pick(want: str, rics: list[dict], ran_context: str) -> dict | None:
    """The RIC a stack's E2 setting names: off -> none; a name -> that one (one gNB connects to one RIC); auto (an earlier
    "any RIC") -> none: the operator chooses the RIC."""
    want = (want or "off").strip()
    if want == "off":
        return None
    # a fixed order (by name), so the same RICs always give the same choice, whatever order they were found in
    usable = sorted((r for r in rics if r["reach"] == "anywhere" or r["context"] == ran_context), key=lambda r: r["name"])
    if want == "auto":
        # never a RIC the operator did not choose (operator 2026-11-27: a stack connected by itself to the RIC on another
        # server): an earlier "any RIC" connects nowhere new; a stack already on one stays (decide: nothing to do)
        return None
    return next((r for r in usable if r["name"] == want), None)


def overlay(kind: str, ric: dict, kpm: bool = True, rc: bool = True, ccc: bool = False) -> dict:
    """The OCUDU `e2` section for one program (gnb, cu or du)."""
    if not PORT_RANGE[0] <= ric["port"] <= PORT_RANGE[1]:
        raise ValueError(f"the RIC's E2 port {ric['port']} is outside the {PORT_RANGE[0]}-{PORT_RANGE[1]} the gNB accepts")
    e2 = {a: True for a in AGENTS[kind]}
    e2.update({"addrs": [ric["addr"]], "port": ric["port"], "e2sm_kpm_enabled": kpm, "e2sm_rc_enabled": rc, "e2sm_ccc_enabled": ccc})
    return {"e2": e2}


def values_files(ric: dict) -> dict[str, dict]:
    """Helm values per chart: the gNB, CU and DU charts' configOverlay, and the rfsim testbed's three sub-charts."""
    one = {k: {"configOverlay": overlay(k, ric)} for k in AGENTS}
    return {**one, "testbed": dict(one)}


def connected_to(values: dict) -> tuple[str, int] | None:
    """The RIC (address, port) a deployed release's values point its E2 at; None: no E2 in them."""
    if not isinstance(values, dict):
        return None
    e2 = (values.get("configOverlay") or {}).get("e2") if isinstance(values.get("configOverlay"), dict) else None
    if isinstance(e2, dict) and e2.get("addrs"):
        return str(e2["addrs"][0]), int(e2.get("port") or 0)
    for v in values.values():
        got = connected_to(v) if isinstance(v, dict) else None
        if got:
            return got
    return None


def decide(want: str, ric: dict | None, now: tuple[str, int] | None) -> str:
    """What the agent does for a running stack: 'connect' (a RIC to reach, the stack not on it), 'disconnect' (E2 off,
    the stack still on one), or '' (nothing). A RIC that went away is not a reason to redeploy: the gNB retries E2."""
    if want and want != "off" and ric and now != (ric["addr"], ric["port"]):
        return "connect"
    if (not want or want == "off") and now:
        return "disconnect"
    return ""
