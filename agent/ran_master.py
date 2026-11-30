# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
"""
ran_master.py — the master (the MDO) learns where a RAN of this agent's runs, the way the core's and the SMO's deploy agents
tell it: POST /api/v1/agents/servers/deployed {server, stack "tossiran", deployed}. The master then watches that server for
the stack and runs its agents (the CU and DU agents of the stack catalog); with `deployed: false` it stops. The deploy's
context goes to its activity feed. Said again every ANNOUNCE_S, so a master that was down or restarted still learns it.
Best effort: a master that does not answer never stops or fails a deploy (the reason is returned, to be logged).
"""
from __future__ import annotations

import json
import os
import urllib.request

STACK = "tossiran"
AGENT = "ran-deploy-agent"
ANNOUNCE_S = 300


def _cfg() -> tuple[str, str]:
    return os.environ.get("TOSSI_RAN_MASTER_URL", "").rstrip("/"), os.environ.get("TOSSI_RAN_MASTER_TOKEN", "")


def _post(path: str, body: dict, opener=urllib.request.urlopen) -> str:
    url, token = _cfg()
    if not url:
        return "no master is set (TOSSI_RAN_MASTER_URL)"
    req = urllib.request.Request(f"{url}{path}", json.dumps(body).encode(),
                                 {"Content-Type": "application/json", "Authorization": f"Bearer {token}"})
    try:
        with opener(req, timeout=5) as r:
            out = json.loads(r.read() or b"{}")
    except Exception as e:  # noqa: BLE001 - the master being down never stops the RAN
        return f"the master did not answer ({type(e).__name__})"
    return "" if out.get("ok", True) else str(out.get("error") or "refused")


def announce(server: str, on: bool, opener=urllib.request.urlopen) -> str:
    """The RAN is on (or gone from) `server`, by the master's name for it. -> "" when the master took it, else why not."""
    return _post("/api/v1/agents/servers/deployed", {"server": server, "stack": STACK, "deployed": bool(on), "self": False}, opener)


def context(server: str, kind: str, detail: str, extra: dict | None = None, opener=urllib.request.urlopen) -> str:
    """One line in the master's activity feed: kind 'ran-deployed' / 'ran-removed'."""
    return _post("/api/v1/agents/activity", {"kind": kind, "agent": AGENT, "detail": detail, "server": server, **(extra or {})}, opener)


SKILLS = [("deploy", "Deploy a RAN stack", "A RAN or ISAC stack on a server, with its fronthaul, PTP and core link; a CU-DU stack (rfsim-cu-du, split72-cu-du ...) brings its CU and DU up joined over F1"),
          ("stop", "Remove a RAN stack", "Uninstall a stack this agent deployed"),
          ("e2", "Integrate a RAN with a Near-RT RIC (E2)", "Connect (integrate) a RAN stack's gNB to a Near-RT RIC over E2, or disconnect it; the stack is redeployed with the RIC's E2 address. Values: stack (the RAN stack), e2 (the RIC's name, or off), apply (true)"),
          ("running", "Running", "Every RAN stack on every cluster, with its parts"),
          ("status", "Status", "A stack's components and their state")]
# how the master (the MDO) calls each skill when a plan step asks for it: method, path under this agent's API
CALLS = {"deploy": ("POST", "/stacks/{stack}/deploy"), "stop": ("POST", "/stacks/{stack}/stop"), "e2": ("POST", "/e2"),
         "running": ("GET", "/running"), "status": ("GET", "/stacks/{stack}/status")}
INTRODUCE_S = 60                                       # within the master's 3-minute live window


def introduce(opener=urllib.request.urlopen, stacks: list | None = None) -> str:
    """This agent in the registry through the master (the MDO): its address, domain and skills. -> "" or why not."""
    addr = os.environ.get("TOSSI_RAN_AGENT_ADDR", "")
    host = addr.rpartition(":")[0]
    if not host or host in ("127.0.0.1", "localhost", "0.0.0.0"):
        return "listening on the loopback only: nobody else could call it"
    return _post("/api/v1/agents/domain-agents",
                 {"name": "ran-deploy-agent", "domain": "ran", "role": "worker", "url": f"http://{addr}/api/deploy", "server": host,
                  "token": os.environ.get("TOSSI_RAN_DEPLOY_TOKEN", ""),
                  "skills": [{"id": i, "name": n, "description": d, **({"call": {"method": CALLS[i][0], "path": CALLS[i][1]}} if i in CALLS else {}),
                              **({"params": {"stack": {"description": "the stack's name", "values": list(stacks)}}}
                                 if stacks and "{stack}" in CALLS.get(i, ("", ""))[1] else {})}
                             for i, n, d in SKILLS]}, opener)
