# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

"""An NTN stack's pass, read from its LEO tracker: in view with the UE served, or over with the UE gone (2026-11-27)."""
import os, sys, tempfile
os.environ.setdefault("TOSSI_RAN_VAR", tempfile.mkdtemp())
sys.path.insert(0, os.path.dirname(__file__))
import ran_agent as r  # noqa: E402


def test_in_view_with_data():
    v = r.pass_view({"sats": [{"now": {"el": 41.2}}], "ue": {"state": "data", "ip": "172.250.0.2", "sync_fails": 0},
                     "events": [{"kind": "link", "title": "Satellite rose above the horizon"}]})
    assert v["phase"] == "in view" and "172.250.0.2" in v["words"]


def test_pass_over_ue_lost():
    v = r.pass_view({"sats": [{"now": {"el": -3.0}}], "ue": {"state": "lost sync", "sync_fails": 1043},
                     "events": [{"kind": "link", "title": "Satellite set below the horizon"}]})
    assert v["phase"] == "over" and "1043" in v["words"] and "Redeploy" in v["words"]


def test_no_tracker_stack_has_no_pass():
    assert r.ntn_pass({"name": "rfsim-gnb", "viz": []}) is None


if __name__ == "__main__":
    for n, f in list(globals().items()):
        if n.startswith("test_"):
            f()
    print("ok")


def test_tracker_read_through_its_node(monkeypatch):
    monkeypatch.setattr(r, "_pods", lambda s: [{"metadata": {"labels": {"app.kubernetes.io/name": "leo-tracker"}}, "status": {"hostIP": "10.9.9.9"}}])
    seen = []
    v = r.ntn_pass({"name": "ntn-leo", "viz": ["leo-tracker"]}, fetch=lambda ip: seen.append(ip) or {"sats": [{"now": {"el": 10}}], "ue": {"state": "registered"}})
    assert seen == ["10.9.9.9"] and v["phase"] == "in view"
