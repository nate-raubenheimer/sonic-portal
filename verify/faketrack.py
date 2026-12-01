#!/usr/bin/env python3
"""Fake SP Track instances: the track side of the wire protocol, for N tracks in one process.

Each track connects to the hub, sends hello, sends track_state after welcome, and answers every ping
with a pong. It prints one JSON line per event on stdout (welcome, reject, armed, reported, cancelled,
closed) and exits once every track's connection has closed, or on SIGTERM. Run one process per track to
mimic a host that gives every plugin its own process (Bitwig "Individually").

With --replay, a window_arm is answered with a window_result once the window would have played in real
time: the hub's 1 s settle margin, one cell hop of grid rounding, the window and the band frame that
settles it. --report-after-s replaces that wait. The result carries the metrics and cells of a replay
file, a JSON object with the window_result fields "metrics", "frames" and "cells_f32le_b64". Track i
replays the i-th --replay file, wrapping round. A window_cancel drops the pending result.

It stands in for SP Track wherever no DAW runs: verify/scenarios/hub_registry.py, mcp_status.py,
mcp_measure.py and verify/mcp_latency.py start it against sp-hubd. track_state starts from
schemas/examples/wire.track_state.json, so the fake always sends a schema-valid state.

usage:
  faketrack.py --port <port> (--token <hex> | --token-file <path>) [--count N] [--name <prefix>] [--uid <uuid>]
               [--level-db <dB>] [--role track|group|master] [--latency <samples>]
               [--replay <file>]... [--report-after-s <seconds>]
"""
from __future__ import annotations

import argparse
import json
import os
import selectors
import socket
import sys
import time
import uuid

EXAMPLES = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "schemas", "examples")


def emit(**fields) -> None:
    print(json.dumps(fields), flush=True)


SETTLE_MARGIN_S = 1.0   # LoopConfig::settle_margin (core/include/sp/loop.h): a window starts this long after the hub plans it


class Track:
    def __init__(self, index: int, port: int, token: str, name: str, uid: str, level_db: float | None,
                 role: str = "track", latency: int = 0, replay: dict | None = None,
                 report_after_s: float | None = None):
        self.index = index
        self.name = name
        self.level_db = level_db
        self.role = role
        self.latency = latency
        self.replay = replay
        self.report_after_s = report_after_s
        self.pending: tuple[float, int, int] | None = None   # (due on time.monotonic(), window, arm's id)
        self.uid = uid
        self.token = token
        self.seq = 0
        self.buf = b""
        self.sock = socket.create_connection(("127.0.0.1", port))
        self.send("hello", proto={"min": 1, "max": 1}, token=token, uid=uid, pid=os.getpid(),
                  parent_pid=os.getppid(), format="clap", plugin_version="0.0.0-fake",
                  resume={"bound_session": None, "layer_rev": 0, "trial": None})

    def send(self, t: str, re: int | None = None, **body) -> None:
        self.seq += 1
        msg = {"v": 1, "id": self.seq, "t": t, **body}
        if re is not None:
            msg["re"] = re
        self.sock.sendall(json.dumps(msg).encode() + b"\n")

    def on_message(self, msg: dict) -> None:
        t = msg.get("t")
        if t == "welcome":
            emit(ev="welcome", i=self.index, track_id=msg["track_id"], bind_to_hub=msg["bind_to_hub"], pid=os.getpid())
            with open(os.path.join(EXAMPLES, "wire.track_state.json")) as f:
                state = json.load(f)
            for key in ("v", "id", "t", "re"):
                state.pop(key, None)
            state["info"]["name"] = self.name
            state["info"]["role"] = self.role
            state["latency_samples"] = self.latency
            if self.level_db is not None:
                state["user"]["level_db"] = self.level_db
            self.send("track_state", **state)
        elif t == "reject":
            emit(ev="reject", i=self.index, code=msg["code"], pid=os.getpid())
        elif t == "ping":
            self.send("pong", n=msg["n"])
        elif t == "window_arm":
            emit(ev="armed", i=self.index, window=msg["window"], start_sample=msg["start_sample"],
                 length_samples=msg["length_samples"])
            if self.replay is not None:
                wait = self.report_after_s
                if wait is None:
                    wait = SETTLE_MARGIN_S + (msg["length_samples"] + msg["fft_n"] + msg["cell_hop"]) / msg["sample_rate"]
                self.pending = (time.monotonic() + wait, msg["window"], msg["id"])
        elif t == "window_cancel":
            emit(ev="cancelled", i=self.index, window=msg["window"])
            if self.pending and self.pending[1] == msg["window"]:
                self.pending = None

    def due(self) -> float | None:
        return self.pending[0] if self.pending else None

    def report(self) -> None:
        _, window, arm_id = self.pending
        self.pending = None
        self.send("window_result", re=arm_id, window=window, metrics=self.replay["metrics"],
                  frames=self.replay["frames"], cells_f32le_b64=self.replay["cells_f32le_b64"], silent=False)
        # CLOCK_MONOTONIC is system-wide, so mcp_measure.py can subtract this from its own reading of it.
        emit(ev="reported", i=self.index, window=window, t=time.clock_gettime(time.CLOCK_MONOTONIC))

    def on_readable(self) -> bool:
        """Handles what arrived. False once the hub closed the connection."""
        try:
            data = self.sock.recv(65536)
        except ConnectionError:
            data = b""
        if not data:
            emit(ev="closed", i=self.index, pid=os.getpid())
            return False
        self.buf += data
        while b"\n" in self.buf:
            line, self.buf = self.buf.split(b"\n", 1)
            self.on_message(json.loads(line))
        return True


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--port", type=int, required=True)
    group = ap.add_mutually_exclusive_group(required=True)
    group.add_argument("--token")
    group.add_argument("--token-file")
    ap.add_argument("--count", type=int, default=1)
    ap.add_argument("--name", default="Fake")
    ap.add_argument("--uid", help="the track uid, with --count 1. Default: a fresh uuid per track")
    ap.add_argument("--level-db", type=float, help="the fader level the human set. Default: the example's -3 dB")
    ap.add_argument("--role", choices=["track", "group", "master"], default="track")
    ap.add_argument("--latency", type=int, default=0, help="latency_samples in track_state")
    ap.add_argument("--replay", action="append", default=[], help="a window_result replay file. Repeat for more")
    ap.add_argument("--report-after-s", type=float, help="seconds from window_arm to the result")
    args = ap.parse_args()
    if args.uid and args.count != 1:
        ap.error("--uid needs --count 1")
    token = args.token
    if args.token_file:
        with open(args.token_file) as f:
            token = f.read().strip()

    replays = []
    for path in args.replay:
        with open(path) as f:
            replays.append(json.load(f))

    sel = selectors.DefaultSelector()
    tracks = []
    for i in range(args.count):
        track = Track(i, args.port, token, f"{args.name} {i + 1}", args.uid or str(uuid.uuid4()), args.level_db, args.role,
                      args.latency, replays[i % len(replays)] if replays else None, args.report_after_s)
        sel.register(track.sock, selectors.EVENT_READ, track)
        tracks.append(track)
    open_tracks = set(tracks)
    while open_tracks:
        dues = [d for d in (t.due() for t in open_tracks) if d is not None]
        timeout = max(0.0, min(dues) - time.monotonic()) if dues else None
        for key, _ in sel.select(timeout):
            if not key.data.on_readable():
                sel.unregister(key.fileobj)
                key.fileobj.close()
                open_tracks.discard(key.data)
        now = time.monotonic()
        for t in list(open_tracks):
            if t.due() is not None and t.due() <= now:
                t.report()
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(0)
