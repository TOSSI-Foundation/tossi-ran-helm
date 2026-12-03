#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
"""tossi-dapp-e3bridge: the dApp DU's E3, read on the pod's loopback and served over HTTP.

E3 (SCTP 127.0.0.1:36423 in the DU pod) has no authentication: it must not leave the pod. This sidecar is an E3 client
there: it subscribes to the Class-C streams the DU advertises (on this port only classc.spectrum and classc.srs_isac carry
data) and keeps, per stream, how many indications came, their rate, the last sequence and the cumulative drops, plus the
latest spectrum's per-PRB power; a second association polls the dApp health summary. It serves:
  GET /health   200 {"ok": true, "e3": <connected>}
  GET /summary  {"e3": {...}, "streams": {name: {...}}, "spectrum": {...}, "srs_isac": {...}, "health": {...},
                 "log": [the last 300 lines: one a second per stream, E3 events]}
The NMS reaches it with a port-forward. It reconnects when the DU restarts (a new route epoch, new associations).

Environment: E3_HOST (127.0.0.1), E3_PORT (36423), E3_STREAMS (empty: every Class-C stream the DU advertises),
BRIDGE_PORT (8110), HEALTH_EVERY_S (5), E3_INTERVAL_MS (100: the bridge's rate per stream).
"""
import collections
import json
import math
import os
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from ocudu_e3.e3ap import E3Client, E3Error, SubscriptionConfig
from ocudu_e3.telemetry import ClassCPortableRecord

HOST = os.environ.get("E3_HOST", "127.0.0.1")
PORT = int(os.environ.get("E3_PORT", "36423"))
WANT = [s for s in os.environ.get("E3_STREAMS", "").split(",") if s]
HTTP_PORT = int(os.environ.get("BRIDGE_PORT", "8110"))
HEALTH_EVERY = float(os.environ.get("HEALTH_EVERY_S", "5"))
# the bridge's own rate per stream: the DU thins its subscription to it (a page needs a few a second, and taking every
# spectrum indication, about 4 MB/s, in Python falls behind: the DU then drops them)
INTERVAL_MS = int(os.environ.get("E3_INTERVAL_MS", "100"))

lock = threading.Lock()
state = {"e3": {"connected": False, "since": None, "error": None, "ran": None, "dapp_id": None, "advertised": [],
                "subscribed": [], "reconnects": 0},
         "streams": {}, "spectrum": None, "srs_isac": None, "health": None, "health_error": None}
# what the dApps see, as text: one line a second per stream plus E3 events (the dApps themselves print nothing)
log = collections.deque(maxlen=300)
C = 299_792_458.0
_hist = collections.deque(maxlen=20)   # the last normalised SRS responses: how much the channel moves


def say(line: str):
    with lock:
        log.append(time.strftime("%H:%M:%S ") + line)


def sensing(snap) -> dict:
    """A plain read of one SRS channel estimate (heuristic, uncalibrated: see the SDK's e3_isac_sensing example).
    delay profile = |IFFT over the comb tones|^2 averaged over the port pairs; variation = how much the normalised
    response differs from its mean over the last 20 snapshots (0 dB floor = static channel)."""
    import numpy as np
    h = snap.h.reshape(-1, snap.frequency_points)
    h = h / (np.mean(np.abs(h)) or 1.0)
    pdp = np.mean(np.abs(np.fft.ifft(h, axis=-1)) ** 2, axis=0)
    half = pdp[: max(1, len(pdp) // 2)]                     # positive delays
    step_ns = 1e9 / (snap.frequency_points * snap.tone_spacing_hz)
    peak = int(np.argmax(half))
    ref = float(np.max(half)) or 1.0
    prof = [round(10 * math.log10(v / ref), 1) if v > 0 else None for v in half.tolist()]
    var = None
    if _hist and _hist[-1].shape == h.shape:
        stack = np.stack(list(_hist) + [h])
        dev = float(np.mean(np.abs(stack - stack.mean(axis=0)) ** 2))
        var = round(10 * math.log10(dev), 1) if dev > 0 else None
    _hist.append(h)
    snr = snap.epre_db - 10 * math.log10(snap.noise_variance) if snap.noise_variance > 0 else None
    return {"rnti": snap.rnti, "sfn": snap.sfn, "slot": snap.slot, "ports": f"{snap.rx_ports}x{snap.tx_ports}",
            "points": snap.frequency_points, "rsrp_db": round(snap.rsrp_db, 1), "epre_db": round(snap.epre_db, 1),
            "snr_db": None if snr is None else round(snr, 1), "ta_ns": snap.timing_advance_ns, "cfo_hz": snap.cfo_hz,
            "delay_step_ns": round(step_ns, 1), "peak_delay_ns": round(peak * step_ns, 1),
            "peak_range_m": round(peak * step_ns * 1e-9 * C, 1), "variation_db": var, "delay_profile_db": prof}


def now() -> float:
    return time.time()


def on_indication(ind):
    rec = ind.record
    t = now()
    with lock:
        s = state["streams"].setdefault(ind.stream, {"count": 0, "bytes": 0, "dropped": 0, "last_seq": None, "last_at": None,
                                                     "rate_hz": 0.0, "_win": []})
        s["count"] += 1
        s["dropped"] = ind.dropped_objects
        s["last_seq"] = ind.sequence
        s["last_at"] = t
        if isinstance(rec, ClassCPortableRecord):
            s["bytes"] += len(rec.metadata) + len(rec.tensor)
            s["interface"] = f"0x{rec.interface_id:08x}"
        win = [w for w in s["_win"] if t - w < 5.0] + [t]
        s["_win"] = win
        s["rate_hz"] = round(len(win) / 5.0, 1)
    if ind.stream == "classc.spectrum" and isinstance(rec, ClassCPortableRecord):
        last = state["spectrum"]
        if last is None or t - last["at"] >= 1.0:  # one decoded snapshot a second is plenty for a page
            try:
                from ocudu_e3.classc import decode_spectrum
                snap = decode_spectrum(rec.metadata, rec.tensor)
                p = [float(v) for v in snap.prb_power().mean(axis=0)]   # (symbols, PRBs): the slot's mean per PRB
                db = [round(10 * math.log10(v), 1) if v > 0 else None for v in p]
                with lock:
                    state["spectrum"] = {"at": t, "sequence": ind.sequence, "nof_prb": snap.nof_prb,
                                         "prb_power_db": db}
                got = [v for v in db if v is not None]
                say(f"spectrum  seq {ind.sequence}  {snap.nof_prb} PRBs  " + (
                    f"mean {sum(got) / len(got):.1f} dB  max {max(got):.1f} dB at PRB {db.index(max(got))}" if got
                    else "no UL power on any PRB"))
            except Exception as e:  # noqa: BLE001
                with lock:
                    state["spectrum"] = {"at": t, "error": f"{type(e).__name__}: {e}"}
                say(f"spectrum  decode failed: {type(e).__name__}: {e}")
    if ind.stream == "classc.srs_isac" and isinstance(rec, ClassCPortableRecord):
        last = state["srs_isac"]
        if last is None or t - last["at"] >= 1.0:
            try:
                from ocudu_e3.classc import decode_srs_isac
                x = sensing(decode_srs_isac(rec.metadata, rec.tensor))
                with lock:
                    state["srs_isac"] = {"at": t, "sequence": ind.sequence, **x}
                say(f"srs-isac  rnti 0x{x['rnti']:04x}  rsrp {x['rsrp_db']} dB  snr {x['snr_db']} dB  ta {x['ta_ns']} ns  "
                    f"cfo {x['cfo_hz']} Hz  peak {x['peak_delay_ns']} ns (~{x['peak_range_m']} m)  variation {x['variation_db']} dB")
            except Exception as e:  # noqa: BLE001
                with lock:
                    state["srs_isac"] = {"at": t, "error": f"{type(e).__name__}: {e}"}
                say(f"srs-isac  decode failed: {type(e).__name__}: {e}")


def stream_loop():
    while True:
        try:
            with E3Client(HOST, PORT, dapp_name="tossi-e3bridge", timeout=5.0) as c:
                setup = c.setup()
                adv = [st.name for f in setup.ran_functions.values() for st in f.streams if st.class_c_portable]
                want = [s for s in (WANT or adv) if s in adv]
                with lock:
                    state["e3"].update(connected=True, since=now(), error=None, ran=str(setup.ran_identifier),
                                       dapp_id=setup.dapp_id, advertised=adv, subscribed=want)
                say(f"E3 connected to {HOST}:{PORT} (dApp id {setup.dapp_id}); streams {', '.join(want) or 'none'}")
                if not want:
                    raise E3Error("the DU advertises no Class-C stream (built without FlatBuffers, or no Class-C dApp)")
                c.subscribe(want, configs=[SubscriptionConfig(s, minimum_interval_ms=INTERVAL_MS) for s in want])
                for ind in c.indications(timeout=1.0):
                    on_indication(ind)
                raise E3Error("the association closed")
        except Exception as e:  # noqa: BLE001  (the DU restarting, not up yet, ...)
            if state["e3"]["connected"] or state["e3"]["error"] != f"{type(e).__name__}: {e}":
                say(f"E3 down: {type(e).__name__}: {e}")
            with lock:
                if state["e3"]["connected"]:
                    state["e3"]["reconnects"] += 1
                state["e3"].update(connected=False, error=f"{type(e).__name__}: {e}")
            time.sleep(3)


def health_loop():
    while True:
        try:
            with E3Client(HOST, PORT, dapp_name="tossi-e3bridge-health", timeout=5.0) as c:
                c.setup()
                while True:
                    h = c.health()
                    with lock:
                        state["health"], state["health_error"] = h, None
                    time.sleep(HEALTH_EVERY)
        except Exception as e:  # noqa: BLE001
            with lock:
                state["health_error"] = f"{type(e).__name__}: {e}"
            time.sleep(HEALTH_EVERY)


def summary() -> dict:
    t = now()
    with lock:
        out = json.loads(json.dumps(state, default=str))
        out["log"] = list(log)
    for s in out["streams"].values():
        s.pop("_win", None)
        s["age_s"] = round(t - s["last_at"], 1) if s.get("last_at") else None
        if s.get("age_s") and s["age_s"] > 5:
            s["rate_hz"] = 0.0
    for k in ("spectrum", "srs_isac"):
        if out[k] and out[k].get("at"):
            out[k]["age_s"] = round(t - out[k]["at"], 1)
    out["e3"]["host"] = f"{HOST}:{PORT}"
    return out


class H(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path == "/health":
            body, code = {"ok": True, "e3": state["e3"]["connected"]}, 200
        elif self.path == "/summary":
            body, code = summary(), 200
        else:
            body, code = {"detail": "not found"}, 404
        data = json.dumps(body).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *a):  # quiet: the NMS polls every second
        pass


if __name__ == "__main__":
    threading.Thread(target=stream_loop, daemon=True).start()
    threading.Thread(target=health_loop, daemon=True).start()
    print(f"tossi-e3bridge: E3 {HOST}:{PORT}, HTTP :{HTTP_PORT}", flush=True)
    ThreadingHTTPServer(("0.0.0.0", HTTP_PORT), H).serve_forever()
