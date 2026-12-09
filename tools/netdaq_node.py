#!/usr/bin/env python3
"""Remote DAQ node for polaris' plrsModuleNetDAQ, and reader for plrsNetRecorder files.

The node runs on the computer with the hardware. polaris connects to it, sends commands
(HELLO, CONFIGURE, START, STOP, PAUSE, RESUME, PING, USER, BYE) and receives the data as DATA
frames. The protocol is described in include/plrsNetProtocol.h.

To read out your own hardware, subclass Node and override the on_* methods and acquire():

    from netdaq_node import Node, Refused

    class MyNode(Node):
        name = "my digitizer"

        def on_configure(self, config):        # dict from the [module.<name>.remote] table
            self.dev = open_device(config["address"])
            if not self.dev:
                raise Refused("device not found")       # polaris gets NAK and stops

        def on_start(self, info):
            self.dev.arm()

        def acquire(self):                      # called repeatedly during the run
            ev = self.dev.read(timeout=0.01)    # do not block for long: commands wait meanwhile
            return ev.to_bytes() if ev else None    # bytes, a list of bytes, or None

        def on_stop(self):
            self.dev.disarm()

    MyNode(port=7000).serve_forever()

Commandline:

    netdaq_node.py serve [--port 7000] [--bind 0.0.0.0]    # run the simulated node
    netdaq_node.py dump run.dat                            # summary of a plrsNetRecorder file

The simulated node sends waveforms in this example format (little-endian), one per DATA frame:

    u64 time in ns since the start of the run, u32 number of samples n, n x u16 samples

Its parameters (the [module.<name>.remote] table): rate (events/s, default 100), samples
(1000), baseline (2000), noise (3), amplitude (500), and for tests refuse = "<COMMAND>" (answer
NAK to that command) and crash_after = N (close the connection after N events).
"""

import argparse
import math
import random
import select
import socket
import struct
import sys
import time

MAGIC = 0x53524C50
VERSION = 1
HEADER = struct.Struct("<IHHII")    # magic, version, type, length, sequence  (16 bytes)

HELLO, CONFIGURE, START, STOP, PAUSE, RESUME, PING, USER, BYE = range(1, 10)
ACK, NAK, DATA, LOG = 0x81, 0x82, 0x90, 0x91
NAMES = {HELLO: "HELLO", CONFIGURE: "CONFIGURE", START: "START", STOP: "STOP", PAUSE: "PAUSE",
         RESUME: "RESUME", PING: "PING", USER: "USER", BYE: "BYE", ACK: "ACK", NAK: "NAK",
         DATA: "DATA", LOG: "LOG"}


class Refused(Exception):
    """Raise in an on_* method to answer NAK; the message is sent to polaris."""


class ProtocolError(Exception):
    pass


def encode(ftype, payload=b"", seq=0):
    if isinstance(payload, str):
        payload = payload.encode()
    return HEADER.pack(MAGIC, VERSION, ftype, len(payload), seq) + payload


def recv_exact(sock, n):
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise ConnectionError("connection closed")
        buf += chunk
    return bytes(buf)


def read_frame(sock):
    """(type, sequence, payload) of the next frame."""
    magic, version, ftype, length, seq = HEADER.unpack(recv_exact(sock, HEADER.size))
    if magic != MAGIC:
        raise ProtocolError(f"bad magic number 0x{magic:08x}")
    if version != VERSION:
        raise ProtocolError(f"protocol version {version}, expected {VERSION}")
    return ftype, seq, recv_exact(sock, length) if length else b""


def parse_config(text):
    """CONFIGURE payload -> dict. polaris sends a TOML document, one "key = value" per line,
    sub-tables as dotted keys (ch0.threshold = 20), which become nested dicts:
    {"ch0": {"threshold": 20}}. Uses tomllib (Python 3.11+); older Pythons get a simple parser
    that handles numbers, booleans, "strings" and one-line arrays of those."""
    try:
        import tomllib
    except ImportError:
        tomllib = None
    if tomllib is not None:
        return tomllib.loads(text)
    out = {}
    for line in text.splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, _, value = line.partition("=")
        d = out
        parts = [k.strip().strip('"') for k in key.split(".")]
        for k in parts[:-1]:
            d = d.setdefault(k, {})
        d[parts[-1]] = _simple_value(value.strip())
    return out


def _simple_value(v):
    if v.startswith("[") and v.endswith("]"):
        inner = v[1:-1].strip()
        if not inner:
            return []
        items, cur, quoted = [], "", False
        for c in inner:
            if c == '"':
                quoted = not quoted
            if c == "," and not quoted:
                items.append(cur.strip())
                cur = ""
            else:
                cur += c
        items.append(cur.strip())
        return [_simple_value(i) for i in items if i]
    if len(v) >= 2 and v[0] == v[-1] in "\"'":
        return v[1:-1].replace('\\"', '"').replace("\\\\", "\\")
    if v in ("true", "false"):
        return v == "true"
    for conv in (lambda x: int(x, 0), float):
        try:
            return conv(v.replace("_", ""))
        except ValueError:
            pass
    return v


class Node:
    """A remote DAQ node. One polaris connects at a time; when it disconnects (or the run ends
    with an error), the node waits for the next connection."""

    name = "netdaq node"

    def __init__(self, port=7000, bind="", verbose=True):
        self.port = port
        self.bind = bind
        self.verbose = verbose
        self.sock = None
        self.running = False
        self.paused = False
        self.data_seq = 0
        self.config = {}

    # ---- override these ---------------------------------------------------------------

    def on_hello(self, text):
        """polaris connected; text is 'polaris <version>'. Return the node's identification."""
        return self.name

    def on_configure(self, config):
        """config: dict of the [module.<name>.remote] table, with its types; sub-tables are
        nested dicts (see parse_config)."""

    def on_start(self, info):
        """info: {'run_start': unix time}. Prepare and start the acquisition."""

    def on_stop(self):
        """Stop the acquisition. Data still returned by acquire() afterwards is not sent;
        send it yourself with self.send_data() before returning if needed."""

    def on_pause(self):
        pass

    def on_resume(self):
        pass

    def on_command(self, text):
        """A command typed in polaris as /<module>/<text>. Return the reply text."""
        raise Refused(f"unknown command: {text}")

    def on_disconnect(self):
        """polaris is gone (BYE, closed or broken connection). Stop the hardware if running."""

    def acquire(self):
        """Called repeatedly while running and not paused. Return the data of one event
        (bytes), several (list of bytes) or None; should not block for more than ~10 ms."""
        time.sleep(0.01)
        return None

    # ---- helpers ------------------------------------------------------------------------

    def send_data(self, payload):
        self.data_seq = (self.data_seq + 1) & 0xFFFFFFFF
        self.sock.sendall(encode(DATA, payload, self.data_seq))

    def log(self, text):
        """Prints text in the polaris log."""
        if self.sock is not None:
            self.sock.sendall(encode(LOG, text))

    def say(self, text):
        if self.verbose:
            print(f"[{time.strftime('%H:%M:%S')}] {text}", flush=True)

    # ---- main loop ----------------------------------------------------------------------

    def serve_forever(self):
        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind((self.bind, self.port))
        srv.listen(1)
        self.port = srv.getsockname()[1]
        self.say(f"{self.name}: listening on port {self.port}")
        try:
            while True:
                conn, addr = srv.accept()
                self.say(f"connection from {addr[0]}:{addr[1]}")
                try:
                    self.handle(conn)
                except (ConnectionError, ProtocolError, OSError) as e:
                    self.say(f"connection ended: {e}")
                finally:
                    if self.running:
                        self.running = False
                        try:
                            self.on_stop()
                        except Exception as e:
                            self.say(f"on_stop: {e}")
                    self.on_disconnect()
                    self.sock = None
                    conn.close()
        finally:
            srv.close()

    def handle(self, conn):
        conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.sock = conn
        self.running = self.paused = False
        while True:
            busy = self.running and not self.paused
            ready, _, _ = select.select([conn], [], [], 0 if busy else 0.5)
            if ready:
                ftype, seq, payload = read_frame(conn)
                if ftype == BYE:
                    self.say("polaris said bye")
                    return
                self.command(ftype, seq, payload.decode(errors="replace"))
            elif busy:
                data = self.acquire()
                if data is None:
                    continue
                for ev in (data if isinstance(data, list) else [data]):
                    self.send_data(ev)

    def command(self, ftype, seq, text):
        name = NAMES.get(ftype, str(ftype))
        if ftype != PING:
            self.say(f"{name} {text.strip()}" if text.strip() and ftype != CONFIGURE else name)
        try:
            reply = ""
            if ftype == HELLO:
                reply = self.on_hello(text)
            elif ftype == CONFIGURE:
                self.config = parse_config(text)
                reply = self.on_configure(self.config)
            elif ftype == START:
                self.data_seq = 0
                reply = self.on_start(parse_config(text))
                self.running, self.paused = True, False
            elif ftype == STOP:
                self.running = False
                reply = self.on_stop()
            elif ftype == PAUSE:
                reply = self.on_pause()
                self.paused = True
            elif ftype == RESUME:
                reply = self.on_resume()
                self.paused = False
            elif ftype == PING:
                pass
            elif ftype == USER:
                reply = self.on_command(text.strip())
            else:
                raise Refused(f"unknown frame type {ftype}")
        except Refused as e:
            self.say(f"refused {name}: {e}")
            self.sock.sendall(encode(NAK, str(e), seq))
            return
        self.sock.sendall(encode(ACK, reply or "", seq))


class SimNode(Node):
    """Simulated digitizer: exponential pulses on a noisy baseline (see the module doc)."""

    name = "simulated digitizer"

    def on_configure(self, config):
        self.rate = float(config.get("rate", 100))
        self.samples = int(config.get("samples", 1000))
        self.baseline = float(config.get("baseline", 2000))
        self.noise = float(config.get("noise", 3))
        self.amplitude = float(config.get("amplitude", 500))
        self.refuse = str(config.get("refuse", "")).upper()
        self.crash_after = int(config.get("crash_after", 0))
        if self.refuse == "CONFIGURE":
            raise Refused("refusing CONFIGURE as asked")
        return f"{self.rate:g} events/s, {self.samples} samples"

    def check_refuse(self, what):
        if self.refuse == what:
            raise Refused(f"refusing {what} as asked")

    def on_start(self, info):
        self.check_refuse("START")
        self.t0 = time.monotonic()
        self.sent = 0
        self.log(f"run started, {self.rate:g} events/s")

    def on_stop(self):
        self.check_refuse("STOP")
        # send the events already due at this moment, as a device flushes its buffer
        for _ in range(max(0, self.due())):
            self.send_data(self.event())
        return f"{self.sent} events sent"

    def on_pause(self):
        self.check_refuse("PAUSE")

    def on_resume(self):
        self.t0 = time.monotonic() - self.sent / self.rate if self.rate > 0 else time.monotonic()

    def on_command(self, text):
        words = text.split()
        if words and words[0] == "rate" and len(words) == 2:
            self.rate = float(words[1])
            self.t0 = time.monotonic() - self.sent / self.rate
            return f"rate set to {self.rate:g} events/s"
        if words == ["status"]:
            return f"{self.sent} events sent, rate {self.rate:g}/s"
        raise Refused(f"unknown command '{text}' (try: status, rate <Hz>)")

    def due(self):
        return int((time.monotonic() - self.t0) * self.rate) - self.sent

    def event(self):
        n = self.samples
        start = n // 5
        amp = self.amplitude * random.expovariate(1.0)
        tau = n / 10
        values = [min(4095, max(0, int(self.baseline + random.gauss(0, self.noise) +
                                      (amp * math.exp(-(i - start) / tau) if i >= start else 0))))
                  for i in range(n)]
        self.sent += 1
        t_ns = int((time.monotonic() - self.t0) * 1e9)
        return struct.pack(f"<QI{n}H", t_ns, n, *values)

    def acquire(self):
        k = self.due()
        if k <= 0:
            time.sleep(min(0.01, 1.0 / self.rate if self.rate > 0 else 0.01))
            return None
        events = [self.event() for _ in range(min(k, 100))]
        if self.crash_after and self.sent >= self.crash_after:
            self.say("crash_after reached: closing the connection")
            self.sock.close()
            raise ConnectionError("simulated crash")
        return events


def read_file(path):
    """Yields (type, sequence, payload) for every frame of a plrsNetRecorder file."""
    with open(path, "rb") as f:
        while True:
            head = f.read(HEADER.size)
            if not head:
                return
            if len(head) < HEADER.size:
                raise ProtocolError(f"{path}: truncated header")
            magic, version, ftype, length, seq = HEADER.unpack(head)
            if magic != MAGIC:
                raise ProtocolError(f"{path}: bad magic number at byte {f.tell() - HEADER.size}")
            payload = f.read(length)
            if len(payload) < length:
                raise ProtocolError(f"{path}: truncated frame")
            yield ftype, seq, payload


def dump(path):
    n = nbytes = gaps = 0
    last = None
    for ftype, seq, payload in read_file(path):
        if ftype == CONFIGURE:
            print(f"configuration: {len(payload)} bytes")
        elif ftype == DATA:
            if last is not None and seq != last + 1:
                gaps += 1
            last = seq
            n += 1
            nbytes += len(payload)
    print(f"{n} events, {nbytes} bytes of data" + (f", {gaps} gaps in the sequence numbers" if gaps else ""))
    return n


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd")
    s = sub.add_parser("serve", help="run the simulated node")
    s.add_argument("--port", type=int, default=7000)
    s.add_argument("--bind", default="", help="address to listen on (default: all)")
    d = sub.add_parser("dump", help="summary of a plrsNetRecorder file")
    d.add_argument("file")
    args = ap.parse_args()
    if args.cmd == "dump":
        dump(args.file)
    else:
        try:
            SimNode(port=getattr(args, "port", 7000), bind=getattr(args, "bind", "")).serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
