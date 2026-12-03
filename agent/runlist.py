# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

"""What runs, on every cluster this agent reaches (the Running card of the NMS's RAN and ISAC Deploy pages).

  clusters(view)                       one context per cluster: the kubeconfig's contexts that reach the same API server
                                       are one cluster (a node context and 'host' can both reach it); a node context wins
  stacks_on(names, stacks, last)       the stacks that a cluster's release names belong to
  state_of(statuses, deploying)        one word for a stack from its releases' Helm statuses
"""
from __future__ import annotations


def clusters(view: dict) -> list[str]:
    server = {c.get("name"): (c.get("cluster") or {}).get("server", "") for c in view.get("clusters") or []}
    by_api: dict[str, list[str]] = {}
    for c in view.get("contexts") or []:
        api = server.get((c.get("context") or {}).get("cluster"), "") or c.get("name", "")
        by_api.setdefault(api, []).append(c.get("name", ""))
    out = []
    for names in by_api.values():
        names = sorted(n for n in names if n)
        if names:
            out.append(next((n for n in names if n != "host"), names[0]))
    return sorted(out)


def stacks_on(names: set[str], stacks: dict[str, dict], last: dict[str, str]) -> dict[str, list[str]]:
    """{stack: its releases found}. A release several stacks name goes to the stack whose deploy installed it last
    (`last`: release -> stack), else to every stack that names it."""
    out: dict[str, list[str]] = {}
    for r in sorted(names):
        mine = [n for n, s in stacks.items() if r in s["rel"].split()]
        for n in ([last[r]] if last.get(r) in mine else mine):
            out.setdefault(n, []).append(r)
    return out


def state_of(statuses: list[str], deploying: bool) -> str:
    if deploying or any(s.startswith("pending") for s in statuses):
        return "deploying"
    if any(s == "failed" for s in statuses):
        return "failed"
    return "deployed"
