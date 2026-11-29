#!/usr/bin/env python3
"""Fake SP Track instances: the track side of the wire protocol, for N tracks in one process.

Each track connects to the hub, sends hello, sends track_state after welcome, and answers every ping
with a pong. It prints one JSON line per event on stdout (welcome, reject, closed) and exits once
every track's connection has closed, or on SIGTERM. Run one process per track to mimic a host that
gives every plugin its own process (Bitwig "Individually").

usage:
  faketrack.py --port <port> (--token <hex> | --token-file <path>) [--count N] [--name <prefix>] [--uid <uuid>]
               [--level-db <dB>]
"""
from __future__ import annotations

import argparse
import json
import os
import selectors
import socket
import sys
import uuid

EXAMPLES = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "schemas", "examples")


def emit(**fields) -> None:
    print(json.dumps(fields), flush=True)


class Track:
    def __init__(self, index: int, port: int, token: str, name: str, uid: str, level_db: float | None):
        self.index = index
        self.name = name
        self.level_db = level_db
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
            if self.level_db is not None:
                state["user"]["level_db"] = self.level_db
            self.send("track_state", **state)
        elif t == "reject":
            emit(ev="reject", i=self.index, code=msg["code"], pid=os.getpid())
        elif t == "ping":
            self.send("pong", n=msg["n"])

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
    args = ap.parse_args()
    if args.uid and args.count != 1:
        ap.error("--uid needs --count 1")
    token = args.token
    if args.token_file:
        with open(args.token_file) as f:
            token = f.read().strip()

    sel = selectors.DefaultSelector()
    for i in range(args.count):
        track = Track(i, args.port, token, f"{args.name} {i + 1}", args.uid or str(uuid.uuid4()), args.level_db)
        sel.register(track.sock, selectors.EVENT_READ, track)
    open_tracks = args.count
    while open_tracks:
        for key, _ in sel.select():
            if not key.data.on_readable():
                sel.unregister(key.fileobj)
                key.fileobj.close()
                open_tracks -= 1
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(0)
