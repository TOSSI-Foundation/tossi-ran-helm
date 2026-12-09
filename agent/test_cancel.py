# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

"""Cancel and Stop during an install (operator 2026-12-07: Cancel showed cancelled, then the same deploy ran again; the
timer went on; Stop did nothing while it installed)."""
import os
import tempfile
import threading
import time

os.environ.setdefault("RAN_AGENT_STATE", tempfile.mkdtemp())
import ran_agent as r  # noqa: E402


def _stack():
    return next(s for n, s in r.STACKS.items() if n == "isac-live-sim")


def test_a_cancelled_job_stops_its_time_holds_e2_and_stays_busy_until_its_worker_ends(monkeypatch):
    gate = threading.Event()
    monkeypatch.setattr(r, "_steps", lambda j, s: gate.wait(10) or True)
    monkeypatch.setattr(r, "target", lambda: "t")
    r.JOBS.clear(); r.E2_HOLD.clear()
    code, v = r.start(_stack(), "deploy", "e2-link")
    assert code == 200
    j = r.JOBS[0]
    j.cancel()
    ended = j.ended
    assert j.state == "cancelled" and ended
    assert "isac-live-sim" in r.E2_HOLD                     # the E2 loop leaves it alone now
    assert j.alive()                                       # its worker still runs: nothing new starts
    code, _ = r.start(_stack(), "deploy", "admin")
    assert code == 409
    gate.set(); j.thread.join(5)
    assert not j.alive() and j.ended == ended and j.state == "cancelled"


def test_stop_during_the_same_stacks_deploy_cancels_it_and_runs_after_it(monkeypatch):
    gate, order = threading.Event(), []
    def steps(j, s):
        if j.action == "deploy":
            gate.wait(10); order.append("deploy ended")
        else:
            order.append("stop ran")
        return True
    monkeypatch.setattr(r, "_steps", steps)
    monkeypatch.setattr(r, "target", lambda: "t")
    r.JOBS.clear(); r.E2_HOLD.clear()
    r.start(_stack(), "deploy", "admin")
    dep = r.JOBS[0]
    code, _ = r.start(_stack(), "stop", "admin")
    assert code == 200 and dep.state == "cancelled"
    stop = r.JOBS[0]
    time.sleep(0.2)
    assert order == []                                     # the stop waits for the deploy to end
    gate.set(); stop.thread.join(5)
    assert order == ["deploy ended", "stop ran"] and stop.state == "ok"


def test_an_operator_deploy_frees_e2_again(monkeypatch):
    monkeypatch.setattr(r, "_steps", lambda j, s: True)
    monkeypatch.setattr(r, "target", lambda: "t")
    r.JOBS.clear(); r.E2_HOLD.clear(); r.E2_HOLD.add("isac-live-sim")
    r.start(_stack(), "deploy", "admin"); r.JOBS[0].thread.join(5)
    assert "isac-live-sim" not in r.E2_HOLD


def test_a_job_read_back_from_disk_never_stops_a_new_one(monkeypatch):
    # operator 2026-12-09: after a restart, the E2 link said "Job object has no attribute thread"
    import json
    d = r.VAR / "jobs" / "20261209151940-9473af"
    d.mkdir(parents=True, exist_ok=True)
    (d / "job.json").write_text(json.dumps({"id": d.name, "stack": "isac-live-sim", "action": "deploy", "user": "admin",
                                            "state": "ok", "rc": 0, "started": 1.0, "ended": 2.0}))
    monkeypatch.setattr(r, "_steps", lambda j, s: True)
    monkeypatch.setattr(r, "target", lambda: "t")
    r.JOBS.clear(); r.E2_HOLD.clear()
    r.load_jobs()
    assert r.JOBS and not r.JOBS[0].alive()
    code, _ = r.start(_stack(), "deploy", "e2-link")
    assert code == 200
    r.JOBS[0].thread.join(5)
