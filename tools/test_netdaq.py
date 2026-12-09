#!/usr/bin/env python3
"""Tests of plrsModuleNetDAQ + plrsNetRecorder against the Python node (netdaq_node.py).

    python3 tools/test_netdaq.py path/to/polaris      (run by ctest)
"""

import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import netdaq_node as nd    # noqa: E402

POLARIS = None


def start_node(node):
    node.verbose = False
    node.port = 0
    t = threading.Thread(target=node.serve_forever, daemon=True)
    t.start()
    deadline = time.time() + 5
    while node.port == 0 and time.time() < deadline:
        time.sleep(0.01)
    return node.port


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


class RecordingSim(nd.SimNode):
    """Remembers the commands and configuration it received."""

    def __init__(self, *a, **k):
        super().__init__(*a, **k)
        self.commands = []

    def command(self, ftype, seq, text):
        self.commands.append(nd.NAMES.get(ftype, ftype))
        super().command(ftype, seq, text)


class Silent(nd.SimNode):
    """Stops answering (and sending) after the run has started."""

    def command(self, ftype, seq, text):
        if ftype == nd.PING:
            return
        super().command(ftype, seq, text)

    def acquire(self):
        time.sleep(0.01)
        return None


class TestNetDAQ(unittest.TestCase):

    def run_polaris(self, port, remote="", extra="", args=(), stdin=None, timeout=60):
        d = self.tmp.name
        cfg = os.path.join(d, "net.toml")
        with open(cfg, "w") as f:
            f.write(f"""
[module.netdaq]
fcn = "plrsModuleNetDAQ"
enable = true
host = "127.0.0.1"
port = {port}
next = "recorder"
connect_timeout = 2
reply_timeout = 3
{extra}
[module.netdaq.remote]
samples = 100
{remote}
[module.recorder]
fcn = "plrsNetRecorder"
enable = true
""")
        out = os.path.join(d, "out.dat")
        cmd = [POLARIS, "--cfg", cfg, "--output", out] + list(args)
        if stdin is None:
            cmd.append("--no-input")
        p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True)
        if stdin:
            for delay, line in stdin:
                time.sleep(delay)
                p.stdin.write(line + "\n")
                p.stdin.flush()
        text, _ = p.communicate(timeout=timeout)
        return p.returncode, text, out

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()

    def tearDown(self):
        self.tmp.cleanup()

    def events(self, path):
        frames = list(nd.read_file(path))
        self.assertEqual(frames[0][0], nd.CONFIGURE)
        return [(seq, payload) for t, seq, payload in frames if t == nd.DATA]

    def test_run(self):
        node = RecordingSim()
        port = start_node(node)
        remote = 'rate = 300\namplitude = 123.5\nlabel = "NaI"\nserial = "007"\nnames = ["a", "b, c"]\n' \
                 '[module.netdaq.remote.ch0]\nthreshold = 20\n'
        rc, text, out = self.run_polaris(port, remote=remote, args=["-t", "2", "--set", "module.netdaq.remote.rate=400"])
        self.assertEqual(rc, 0, text)
        self.assertEqual(node.commands, ["HELLO", "CONFIGURE", "START", "STOP"])
        self.assertEqual(node.config["rate"], 400)          # --set applies to the node too
        self.assertEqual(node.config["amplitude"], 123.5)
        self.assertEqual(node.config["label"], "NaI")
        self.assertEqual(node.config["serial"], "007")      # stays a string
        self.assertEqual(node.config["names"], ["a", "b, c"])
        self.assertEqual(node.config["ch0"], {"threshold": 20})
        evs = self.events(out)
        self.assertGreater(len(evs), 500)
        self.assertEqual(len(evs), node.sent, "every event sent must be recorded")
        self.assertEqual([s for s, _ in evs], list(range(1, len(evs) + 1)))
        t_ns, n = struct.unpack_from("<QI", evs[0][1])
        self.assertEqual(n, 100)
        self.assertEqual(len(evs[0][1]), 12 + 2 * n)
        self.assertIn(f"received {len(evs)} events", text)
        self.assertIn(f"recorded {len(evs)} events", text)
        self.assertNotIn("Error", text)

    def test_fast_with_few_buffers(self):
        # the node is slowed by TCP flow control instead of data being lost
        node = RecordingSim()
        port = start_node(node)
        rc, text, out = self.run_polaris(port, remote="rate = 20000", extra="buff_depth = 4", args=["-t", "2"])
        self.assertEqual(rc, 0, text)
        evs = self.events(out)
        self.assertGreater(len(evs), 1000)
        self.assertEqual(len(evs), node.sent)
        self.assertEqual([s for s, _ in evs], list(range(1, len(evs) + 1)))

    def test_refused_start(self):
        port = start_node(RecordingSim())
        rc, text, _ = self.run_polaris(port, remote='refuse = "START"', args=["-t", "2"])
        self.assertEqual(rc, 1, text)
        self.assertIn("the node refused START: refusing START as asked", text)

    def test_refused_configure(self):
        port = start_node(RecordingSim())
        rc, text, _ = self.run_polaris(port, remote='refuse = "CONFIGURE"', args=["-t", "2"])
        self.assertEqual(rc, 1, text)
        self.assertIn("the node refused CONFIGURE", text)

    def test_node_crash(self):
        port = start_node(RecordingSim())
        rc, text, _ = self.run_polaris(port, remote="rate = 200\ncrash_after = 50", args=["-t", "10"])
        self.assertEqual(rc, 1, text)
        self.assertIn("the node closed the connection", text)

    def test_unreachable(self):
        rc, text, _ = self.run_polaris(free_port(), args=["-t", "2"])
        self.assertEqual(rc, 1, text)
        self.assertIn("cannot connect to 127.0.0.1", text)

    def test_keepalive(self):
        port = start_node(Silent())
        t0 = time.time()
        rc, text, _ = self.run_polaris(port, extra="keepalive = 0.5", args=["-t", "20"])
        self.assertEqual(rc, 1, text)
        self.assertIn("no answer from the node", text)
        self.assertLess(time.time() - t0, 10)

    def test_commands_pause_resume(self):
        node = RecordingSim()
        port = start_node(node)
        rc, text, out = self.run_polaris(port, remote="rate = 100", stdin=[
            (1.0, "/netdaq/status"), (0.3, "/netdaq/bogus"), (0.3, "pause"), (0.5, "resume"),
            (0.5, "/netdaq/rate 50"), (0.5, "q")])
        self.assertEqual(rc, 0, text)
        self.assertEqual(node.commands, ["HELLO", "CONFIGURE", "START", "USER", "USER", "PAUSE", "RESUME",
                                         "USER", "STOP"])
        self.assertRegex(text, r"node: \d+ events sent, rate 100/s")
        self.assertIn("the node refused USER: unknown command 'bogus'", text)
        self.assertIn("node: rate set to 50 events/s", text)
        self.assertEqual(len(self.events(out)), node.sent)


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit("usage: test_netdaq.py path/to/polaris [unittest options]")
    POLARIS = os.path.abspath(sys.argv.pop(1))
    unittest.main()
