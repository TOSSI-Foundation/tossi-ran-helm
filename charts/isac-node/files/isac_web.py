#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
"""Live range-Doppler maps of the ISAC node, as JSON for the NMS: coRAN Labs' own receiver
(tools/isac/isac_range_doppler.py, unchanged) runs in a child process with its matplotlib plotter swapped for one that
prints each map it would draw, and this server keeps the latest.

    isac_web.py [--http 127.0.0.1:8510] [--udp 127.0.0.1:5556] [--config config.json] [--tools /opt/isac/tools]
                [--recordings DIR]

    GET  /map     the latest map: range and velocity axes, dB per cell (range x velocity), colour floor and top,
                  confirmed tracks, PRF, drops, direct-path walk, clutter cancellation
    GET  /status  the receiver's state, its last log lines, the recordings it can replay
    GET  /config  the receiver's options now;  PUT /config {options}: restart the receiver with them

Options are isac_range_doppler.py's own flags, by their long names with "_" for "-" ({"cpi": 32, "unfold": true}).
"replay": a recording's file name in --recordings (a --record .npz) replays it at its own pace, in a loop: the map
without a USRP. No authentication: keep --http on loopback (the deploy agent reaches it on the node).
"""
import argparse
import json
import os
import subprocess
import sys
import threading
import time
from collections import deque
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

# the receiver flags as the reference testbed runs the map (README "Then the map")
DEFAULTS = {"csi_type": "trs", "cpi": 32, "min_range": 0.5, "max_range": 6.0, "clutter_rank": -1, "dyn_range": 15.0,
            "update_every": 25}
STATE = {"map": None, "maps": 0, "started": None, "exit": None, "log": deque(maxlen=60), "config": {}}
LOCK = threading.Lock()
CHILD = {"p": None}


def argv_of(cfg, recordings, udp):
    host, _, port = udp.rpartition(":")
    out = [] if cfg.get("replay") else ["--bind", host, "--port", port]  # the UE's stream, on loopback only
    for k, v in cfg.items():
        if k == "replay":
            if v:
                out += ["--replay", os.path.join(recordings, os.path.basename(str(v)))]
            continue
        flag = "--" + k.replace("_", "-")
        if isinstance(v, bool):
            out += [flag] if v else []
        elif v is not None and v != "":
            out += [flag, str(v)]
    return out


def worker(tools):
    """In the child: the receiver's main() with a plotter that prints maps (one JSON line each) and a replay that keeps
    the recording's own pace, looping."""
    sys.path.insert(0, tools)
    import numpy as np
    import isac_range_doppler as rd

    out = sys.stdout
    sys.stdout = sys.stderr  # the receiver's own prints go to the log, not the map stream

    def make_plotter(args, ranges):
        keep = ranges <= args.max_range
        lo = rd.noise_ceiling_db(args.cpi * int(keep.sum())) if args.scale == "noise" else -args.dyn_range
        hi = lo + args.dyn_range if args.scale == "noise" else 0.0
        rk = [round(float(r), 3) for r in ranges[keep]]

        def update(mag_db, v_max, prf, drops, drift, cancel_db, duty=None, tracks=None):
            n = mag_db.shape[0]
            m = {"t": time.time(), "ranges": rk, "v_max": float(v_max),
                 "velocities": [round(float(v), 4) for v in np.linspace(-v_max, v_max, n)],
                 "db": np.round(mag_db[:, keep].T.astype(float), 1).tolist(), "floor": round(float(lo), 1), "top": round(float(hi), 1),
                 "prf": round(float(prf), 1), "drops": int(drops), "walk_m": round(float(drift[0]), 3) if drift else None,
                 "cancel_db": round(float(cancel_db), 1) if cancel_db else None, "on_grid": round(float(duty), 3) if duty is not None else None,
                 "tracks": [{"id": int(t["id"]), "range": round(float(t["range"]), 2), "vel": round(float(t["vel"]), 3)} for t in (tracks or [])]}
            out.write(json.dumps(m) + "\n")
            out.flush()
            return True
        return update

    def make_rt_plotter(args, ranges):
        keep = ranges <= args.max_range

        def update(img_db):
            out.write(json.dumps({"t": time.time(), "mode": "range-time", "ranges": [round(float(r), 3) for r in ranges[keep]],
                                  "db": np.round(np.asarray(img_db)[keep].astype(float), 1).tolist()}) + "\n")
            out.flush()
            return True
        return update

    replay = rd.replay_source

    def paced(path):
        while True:  # loop the recording, each snapshot at its own time (slot index x slot length)
            t0 = s0 = None
            for s in replay(path):
                us = 1000.0 / (s.slots_per_frame / 10.0)
                if t0 is None:
                    t0, s0 = time.time(), s.t
                wait = t0 + (s.t - s0) * us / 1e6 - time.time()
                if wait > 0:
                    time.sleep(wait)
                yield s

    rd.make_plotter, rd.make_rt_plotter, rd.replay_source = make_plotter, make_rt_plotter, paced
    sys.argv = ["isac_range_doppler.py"] + sys.argv[sys.argv.index("--") + 1:]
    rd.main()


def run(cfg, a):
    """(Re)start the receiver with `cfg`; read its maps and log lines."""
    stop()
    argv = [sys.executable, "-u", os.path.abspath(__file__), "--worker", "--tools", a.tools, "--"] + argv_of(cfg, a.recordings, a.udp)
    p = subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
    CHILD["p"] = p
    with LOCK:
        STATE.update(map=None, maps=0, started=time.time(), exit=None, config=cfg)
        STATE["log"].append(f"$ isac_range_doppler.py {' '.join(argv[argv.index('--') + 1:])}")

    def maps():
        for line in p.stdout:
            try:
                m = json.loads(line)
            except ValueError:
                continue
            with LOCK:
                STATE["map"], STATE["maps"] = m, STATE["maps"] + 1

    def logs():
        for line in p.stderr:
            line = line.rstrip()
            if line:
                with LOCK:
                    STATE["log"].append(line[:300])
        rc = p.wait()
        with LOCK:
            if CHILD["p"] is p:
                STATE["exit"] = rc
                STATE["log"].append(f"[receiver exited: {rc}]")

    threading.Thread(target=maps, daemon=True).start()
    threading.Thread(target=logs, daemon=True).start()


def stop():
    p = CHILD["p"]
    CHILD["p"] = None
    if p and p.poll() is None:
        p.terminate()
        try:
            p.wait(5)
        except subprocess.TimeoutExpired:
            p.kill()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--http", default="127.0.0.1:8510")
    ap.add_argument("--udp", default="127.0.0.1:5556", help="where the UE streams (its --isac-udp)")
    ap.add_argument("--config", help="JSON file of receiver options (defaults: the reference testbed's map flags)")
    ap.add_argument("--tools", default=os.environ.get("ISAC_TOOLS", "/opt/isac/tools"))
    ap.add_argument("--recordings", default="/recordings")
    ap.add_argument("--worker", action="store_true", help=argparse.SUPPRESS)
    a, _ = ap.parse_known_args()
    if a.worker:
        return worker(a.tools)
    cfg = dict(DEFAULTS)
    if a.config and os.path.exists(a.config):
        with open(a.config) as f:
            text = f.read().strip()  # empty (the chart's default): the defaults
        cfg = json.loads(text) if text else cfg
    run(cfg, a)

    class H(BaseHTTPRequestHandler):
        def _send(self, code, obj):
            b = json.dumps(obj).encode()
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(b)))
            self.end_headers()
            self.wfile.write(b)

        def do_GET(self):
            with LOCK:
                if self.path == "/map":
                    return self._send(200, STATE["map"] or {"waiting": True})
                if self.path == "/config":
                    return self._send(200, STATE["config"])
                if self.path == "/status":
                    recs = sorted(f for f in os.listdir(a.recordings) if f.endswith(".npz")) if os.path.isdir(a.recordings) else []
                    p = CHILD["p"]
                    return self._send(200, {"running": bool(p and p.poll() is None), "exit": STATE["exit"], "maps": STATE["maps"],
                                            "started": STATE["started"], "last_map": (STATE["map"] or {}).get("t"),
                                            "config": STATE["config"], "recordings": recs, "log": list(STATE["log"])})
            self._send(404, {"detail": "GET /map, /status, /config"})

        def do_PUT(self):
            if self.path != "/config":
                return self._send(404, {"detail": "PUT /config"})
            try:
                cfg = json.loads(self.rfile.read(int(self.headers.get("Content-Length") or 0)) or b"{}")
                assert isinstance(cfg, dict)
            except (ValueError, AssertionError):
                return self._send(400, {"detail": "a JSON object of receiver options"})
            run(cfg, a)
            self._send(200, cfg)

        def log_message(self, *x):
            pass

    host, _, port = a.http.rpartition(":")
    print(f"ISAC range-Doppler on http://{host}:{port} (/map /status /config)", file=sys.stderr, flush=True)
    try:
        ThreadingHTTPServer((host, int(port)), H).serve_forever()
    finally:
        stop()


if __name__ == "__main__":
    main()
