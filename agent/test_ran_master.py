# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

# python3 agent/test_ran_master.py : the master learns where a RAN of this agent's runs (ran_master.py)
import io
import json
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ran_master as m  # noqa: E402


class Resp(io.BytesIO):
    def __enter__(self):
        return self

    def __exit__(self, *a):
        return False


sent = []


def opener(req, timeout=0):
    sent.append((req.full_url, dict(req.header_items()), json.loads(req.data)))
    return Resp(b'{"ok": true}')


os.environ.pop("TOSSI_RAN_MASTER_URL", None)
assert "no master is set" in m.announce("192-168-1-113", True, opener) and not sent      # no master: nothing sent, said
os.environ.update(TOSSI_RAN_MASTER_URL="http://127.0.0.1:30890/", TOSSI_RAN_MASTER_TOKEN="tok")
assert m.announce("192-168-1-113", True, opener) == ""
url, hdr, body = sent[-1]
assert url == "http://127.0.0.1:30890/api/v1/agents/servers/deployed" and hdr["Authorization"] == "Bearer tok"
assert body == {"server": "192-168-1-113", "stack": "tossiran", "deployed": True, "self": False}
m.context("192-168-1-113", "ran-deployed", "split72 is up", {"stack_name": "split72"}, opener)
assert sent[-1][2] == {"kind": "ran-deployed", "agent": "ran-deploy-agent", "detail": "split72 is up", "server": "192-168-1-113", "stack_name": "split72"}


def down(req, timeout=0):
    raise OSError("refused")


assert "did not answer" in m.announce("x", True, down)                                       # never raised
assert m.announce("x", True, lambda r, timeout=0: Resp(b'{"ok": false, "error": "no such server"}')) == "no such server"
os.environ.update(TOSSI_RAN_AGENT_ADDR="192.0.2.9:8096", TOSSI_RAN_DEPLOY_TOKEN="agent-tok")
assert m.introduce(opener) == ""                                                             # each skill says how the master calls it
url, hdr, body = sent[-1]
assert url.endswith("/api/v1/agents/domain-agents") and body["token"] == "agent-tok" and body["url"] == "http://192.0.2.9:8096/api/deploy"
calls = {s["id"]: s.get("call") for s in body["skills"]}
assert calls["deploy"] == {"method": "POST", "path": "/stacks/{stack}/deploy"} and calls["running"] == {"method": "GET", "path": "/running"}
assert set(calls) == {i for i, _, _ in m.SKILLS} and all(calls.values())
assert m.introduce(opener, stacks=["split72", "isac-live"]) == ""
sk = {s["id"]: s for s in sent[-1][2]["skills"]}
assert sk["deploy"]["params"]["stack"]["values"] == ["split72", "isac-live"] and "params" not in sk["running"]
print("ok ran_master")
