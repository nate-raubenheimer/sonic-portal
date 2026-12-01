#!/usr/bin/env python3
"""A scripted fake hub for SP Track: the hub side of the wire protocol, with every message logged.

It binds the first free port in 47900..47909 on 127.0.0.1, publishes a discovery record in <dir>/hubs/,
and answers each hello: welcome (binding the track) when the token matches, reject bad_token and close
when it does not. It pings every connection once a second and answers pings. Every line in or out is
one JSON line on stdout: {"ts": <wall ms>, "ev": "in" | "out", "conn": n, "msg": {...}}, plus
listening, accepted and closed. It withdraws its record and exits on SIGTERM or SIGINT, or when the
process that started it exits. SIGKILL leaves the record, which discovery drops once the pid is dead.

usage:
  wirehub.py [--dir <discovery dir>] [--token <hex>] [--session <uuid>] [--label <label>] [--stdin]

--dir defaults to ~/Library/Caches/SonicPortal, where SP Track looks. Without --token it uses the
token file in --dir, creating it the way SP Track does if it is missing. --token with any other value
makes every hello fail with bad_token. --session defaults to a fresh uuid; pass the same one to a
restarted hub so tracks bound to the first one bind to it again.

--stdin scripts the hub's commands. Each line on stdin is one message without its envelope, such as
{"t": "layer_set", "trial": 1, "op": "trial", "layer": {...}, "ramp_ms": 50, "layer_rev": 1} or
{"t": "window_arm", "window": 1, "start_sample": 0, "length_samples": 384000, ...}, and goes to every
welcomed track with the next id. The out line logs that id, so a reader can match the answer's re
to it. The window_result and window_abort lines that come back are in the log.

It stands in for the hub when the real SP Track runs in REAPER: verify/scenarios/track_connect.py,
agent_layer.py and window_capture.py start it from their hooks and read its stdout log. It speaks
only the wire protocol, not MCP, although its record names an mcp_url.
"""
from __future__ import annotations

import argparse
import json
import os
import pwd
import secrets
import selectors
import signal
import socket
import sys
import time
import uuid

PORTS = range(47900, 47910)   # kHubPortFirst and kHubPortCount in core/include/sp/wire.h: the ports SP Track scans
HEARTBEAT_S = 1.0   # HubConfig::heartbeat, so SP Track sees the ping rate the real hub sends


def now_ms() -> int:
    return int(time.time() * 1000)


def emit(**fields) -> None:
    print(json.dumps({"ts": now_ms(), **fields}), flush=True)


def default_dir() -> str:
    # getpwuid, not $HOME, as SP Track does.
    return os.path.join(pwd.getpwuid(os.getuid()).pw_dir, "Library", "Caches", "SonicPortal")


def read_or_create_token(path: str) -> str:
    """The token file's token, creating it as SP Track's FileToken does: a 0600 temp file, then a hard link."""
    if not os.path.exists(path):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        tmp = f"{path}.{secrets.token_hex(8)}.tmp"
        fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, "w") as f:
            f.write(secrets.token_hex(32) + "\n")
        try:
            os.link(tmp, path)
        except FileExistsError:
            pass  # another creator won; use its token
        os.unlink(tmp)
    with open(path) as f:
        return f.read().strip()


class Conn:
    def __init__(self, n: int, sock: socket.socket):
        self.n = n
        self.sock = sock
        self.buf = b""
        self.out = b""
        self.welcomed = False


class Hub:
    def __init__(self, args):
        self.dir = args.dir
        self.token = args.token or read_or_create_token(os.path.join(self.dir, "token"))
        self.session = args.session or str(uuid.uuid4())
        self.label = args.label
        self.instance = f"{os.getpid()}-wirehub"
        self.sel = selectors.DefaultSelector()
        self.conns: dict[int, Conn] = {}
        self.next_conn = 1
        self.seq = 0
        self.ping_n = 0
        self.listener = self.bind()
        self.port = self.listener.getsockname()[1]
        self.sel.register(self.listener, selectors.EVENT_READ, None)
        self.record = os.path.join(self.dir, "hubs", self.instance + ".json")
        self.commands = b""
        if args.stdin:
            os.set_blocking(0, False)
            self.sel.register(0, selectors.EVENT_READ, "stdin")

    @staticmethod
    def bind() -> socket.socket:
        for port in PORTS:
            s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            try:
                s.bind(("127.0.0.1", port))
            except OSError:
                s.close()
                continue
            s.listen(64)
            s.setblocking(False)
            return s
        raise SystemExit("wirehub: every port in 47900..47909 is taken")

    def publish(self) -> None:
        os.makedirs(os.path.dirname(self.record), exist_ok=True)
        rec = {"session": self.session, "label": self.label, "instance": self.instance, "pid": os.getpid(),
               "standby": False, "port": self.port, "mcp_url": f"http://127.0.0.1:{self.port}/mcp",
               "started_unix_ms": now_ms(), "version": "0.0.0-wirehub"}
        tmp = self.record + ".tmp"
        with open(tmp, "w") as f:
            json.dump(rec, f)
        os.replace(tmp, self.record)

    def withdraw(self) -> None:
        try:
            os.unlink(self.record)
        except FileNotFoundError:
            pass

    def send(self, c: Conn, t: str, re: int | None = None, **body) -> None:
        self.seq += 1
        msg = {"v": 1, "id": self.seq, "t": t, **body}
        if re is not None:
            msg["re"] = re
        emit(ev="out", conn=c.n, msg=msg)
        c.out += json.dumps(msg).encode() + b"\n"
        self.flush(c)

    def flush(self, c: Conn) -> None:
        try:
            while c.out:
                sent = c.sock.send(c.out)
                c.out = c.out[sent:]
        except BlockingIOError:
            pass
        except OSError:
            self.close(c, "send failed")

    def close(self, c: Conn, why: str) -> None:
        if c.n not in self.conns:
            return
        del self.conns[c.n]
        self.sel.unregister(c.sock)
        c.sock.close()
        emit(ev="closed", conn=c.n, why=why)

    def accept(self) -> None:
        while True:
            try:
                sock, _ = self.listener.accept()
            except BlockingIOError:
                return
            sock.setblocking(False)
            c = Conn(self.next_conn, sock)
            self.next_conn += 1
            self.conns[c.n] = c
            self.sel.register(sock, selectors.EVENT_READ, c)
            emit(ev="accepted", conn=c.n)

    def read(self, c: Conn) -> None:
        try:
            data = c.sock.recv(65536)
        except BlockingIOError:
            return
        except OSError:
            data = b""
        if not data:
            self.close(c, "peer closed")
            return
        c.buf += data
        while b"\n" in c.buf and c.n in self.conns:
            line, c.buf = c.buf.split(b"\n", 1)
            try:
                msg = json.loads(line)
            except json.JSONDecodeError:
                emit(ev="in", conn=c.n, bad=line.decode(errors="replace"))
                continue
            emit(ev="in", conn=c.n, msg=msg)
            self.on_message(c, msg)

    def on_message(self, c: Conn, msg: dict) -> None:
        t = msg.get("t")
        if t == "hello" and not c.welcomed:
            if msg.get("token") != self.token:
                self.send(c, "reject", re=msg.get("id"), code="bad_token",
                          message="The token does not match this install's token file.")
                self.close(c, "rejected")
                return
            c.welcomed = True
            track_id = "trk_" + msg["uid"].replace("-", "")[:6]
            self.send(c, "welcome", re=msg.get("id"), proto=1,
                      hub={"session": self.session, "label": self.label, "pid": os.getpid(), "version": "0.0.0-wirehub"},
                      track_id=track_id, bind_to_hub=True, heartbeat_ms=int(HEARTBEAT_S * 1000))
        elif t == "ping":
            self.send(c, "pong", n=msg["n"])

    def read_commands(self) -> None:
        try:
            data = os.read(0, 65536)
        except BlockingIOError:
            return
        if not data:
            self.sel.unregister(0)
            return
        self.commands += data
        while b"\n" in self.commands:
            line, self.commands = self.commands.split(b"\n", 1)
            if not line.strip():
                continue
            body = json.loads(line)
            t = body.pop("t")
            for c in list(self.conns.values()):
                if c.welcomed:
                    self.send(c, t, **body)

    def ping_all(self) -> None:
        self.ping_n += 1
        for c in list(self.conns.values()):
            if c.welcomed:
                self.send(c, "ping", n=self.ping_n)

    def run(self, stop) -> None:
        self.publish()
        emit(ev="listening", port=self.port, instance=self.instance, session=self.session)
        parent = os.getppid()
        next_ping = time.monotonic() + HEARTBEAT_S
        while not stop():
            # An orphan is reparented, so a changed parent pid means the process that started it exited.
            if os.getppid() != parent:
                break
            for key, _ in self.sel.select(timeout=max(0.0, min(0.2, next_ping - time.monotonic()))):
                if key.data is None:
                    self.accept()
                elif key.data == "stdin":
                    self.read_commands()
                else:
                    self.read(key.data)
            if time.monotonic() >= next_ping:
                self.ping_all()
                next_ping += HEARTBEAT_S
        self.withdraw()
        emit(ev="stopped")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--dir", default=default_dir())
    ap.add_argument("--token")
    ap.add_argument("--session")
    ap.add_argument("--label", default="wirehub")
    ap.add_argument("--stdin", action="store_true", help="send each JSON line on stdin to every welcomed track")
    args = ap.parse_args()
    stopping = []
    signal.signal(signal.SIGTERM, lambda *_: stopping.append(1))
    signal.signal(signal.SIGINT, lambda *_: stopping.append(1))
    Hub(args).run(lambda: bool(stopping))
    return 0


if __name__ == "__main__":
    sys.exit(main())
