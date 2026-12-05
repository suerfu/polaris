#!/usr/bin/env python3
"""Real-time plot of data streamed by polaris' plrsModuleInterface.

The interface module sends whitespace-separated numbers over a socket.
This script reads the socket settings from the same TOML file polaris uses,
so both sides always agree on host, port and mode:

  * [module.<name>] without `hostname`: polaris listens, this script connects.
  * [module.<name>] with `hostname`:    polaris connects, this script listens.
  * domain = "unix" uses the socket file given by `path`.

Optional plot settings are read from a [plot] table, which polaris ignores.

usage:
    python3 live_plot.py demo2.toml                      # interactive window
    python3 live_plot.py demo2.toml --save walk.png -d 5 # headless snapshot after 5 s
"""

import argparse
import collections
import os
import socket
import sys
import threading
import time

try:
    import tomllib                      # Python 3.11+
except ModuleNotFoundError:             # pragma: no cover
    import tomli as tomllib             # pip install tomli


class StreamReader(threading.Thread):
    """Reads numbers from a socket in the background and keeps the most recent ones."""

    def __init__(self, sock_factory, window):
        super().__init__(daemon=True)
        self.sock_factory = sock_factory
        self.lock = threading.Lock()
        self.x = collections.deque(maxlen=window)
        self.y = collections.deque(maxlen=window)
        self.count = 0              # total samples received
        self.status = "waiting for polaris..."
        self.stopped = threading.Event()

    def run(self):
        try:
            conn = self.sock_factory(self)
        except OSError as e:
            self.status = f"connection failed: {e}"
            return
        if conn is None:
            return
        self.status = "connected"

        partial = b""
        with conn:
            while not self.stopped.is_set():
                try:
                    chunk = conn.recv(65536)
                except OSError as e:
                    self.status = f"connection error: {e}"
                    return
                if not chunk:
                    self.status = "polaris closed the connection"
                    return

                # A message may end in the middle of a number: keep the incomplete token for later.
                data = partial + chunk
                if data[-1:].isspace():
                    tokens, partial = data.split(), b""
                else:
                    tokens = data.split()
                    partial = tokens.pop() if tokens else b""

                values = []
                for t in tokens:
                    try:
                        values.append(float(t))
                    except ValueError:
                        pass
                with self.lock:
                    for v in values:
                        self.x.append(self.count)
                        self.y.append(v)
                        self.count += 1

    def snapshot(self):
        with self.lock:
            return list(self.x), list(self.y), self.count


def make_socket_factory(iface, args):
    """Returns a function that produces a connected socket according to the interface module settings."""
    domain = iface.get("domain", "inet")
    polaris_is_client = bool(iface.get("hostname"))

    if domain == "unix":
        family, address = socket.AF_UNIX, args.path or iface.get("path")
        if not address:
            sys.exit("error: domain is 'unix' but no path is given")
    elif domain == "inet":
        port = args.port or iface.get("port")
        if not port:
            sys.exit("error: no port given in the config file or on the commandline")
        host = args.host or ("" if polaris_is_client else "localhost")
        family, address = socket.AF_INET, (host, int(port))
    else:
        sys.exit(f"error: unknown domain '{domain}'")

    def connect(reader):
        # polaris is the server: retry until it is listening.
        while not reader.stopped.is_set():
            s = socket.socket(family, socket.SOCK_STREAM)
            try:
                s.connect(address)
                return s
            except OSError:
                s.close()
                time.sleep(0.5)
        return None

    def listen(reader):
        # polaris is the client: wait for it to connect.
        if family == socket.AF_UNIX and os.path.exists(address):
            os.unlink(address)
        srv = socket.socket(family, socket.SOCK_STREAM)
        if family == socket.AF_INET:
            srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind(address)
        srv.listen(1)
        srv.settimeout(0.5)
        reader.status = f"listening on {address}, waiting for polaris..."
        with srv:
            while not reader.stopped.is_set():
                try:
                    conn, _ = srv.accept()
                    conn.settimeout(None)
                    return conn
                except socket.timeout:
                    pass
        return None

    return listen if polaris_is_client else connect


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("config", nargs="?", default=os.path.join(here, "demo2.toml"), help="polaris TOML config file")
    ap.add_argument("-m", "--module", default="interface", help="name of the interface module in [module.*]")
    ap.add_argument("--host", help="override host to connect to / bind on")
    ap.add_argument("--port", type=int, help="override TCP port")
    ap.add_argument("--path", help="override unix socket path")
    ap.add_argument("-w", "--window", type=int, help="number of most recent samples to show")
    ap.add_argument("--save", metavar="FILE", help="save a snapshot to FILE and exit (no window needed)")
    ap.add_argument("-d", "--duration", type=float, default=5.0, help="seconds to collect data before --save")
    args = ap.parse_args()

    with open(args.config, "rb") as f:
        cfg = tomllib.load(f)
    iface = cfg.get("module", {}).get(args.module)
    if iface is None:
        sys.exit(f"error: no [module.{args.module}] table in {args.config}")
    plot_cfg = cfg.get("plot", {})
    window = args.window or int(plot_cfg.get("window", 2000))
    interval_ms = int(plot_cfg.get("interval_ms", 50))
    title = plot_cfg.get("title", "polaris live data")

    if args.save:
        import matplotlib
        matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from matplotlib.animation import FuncAnimation

    reader = StreamReader(make_socket_factory(iface, args), window)
    reader.start()

    fig, ax = plt.subplots(figsize=(9, 4.5))
    line, = ax.plot([], [], lw=1.2)
    ax.set_xlabel(plot_cfg.get("xlabel", "sample"))
    ax.set_ylabel(plot_cfg.get("ylabel", "value"))
    ax.grid(True, alpha=0.3)
    ax.set_title(title, fontsize=10)
    fig.tight_layout()

    rate = {"t": time.monotonic(), "n": 0, "hz": 0.0}

    def update(_frame):
        x, y, count = reader.snapshot()
        now = time.monotonic()
        if now - rate["t"] >= 1.0:
            rate["hz"] = (count - rate["n"]) / (now - rate["t"])
            rate["t"], rate["n"] = now, count
        if x:
            line.set_data(x, y)
            ax.set_xlim(x[0], max(x[-1], x[0] + 1))
            lo, hi = min(y), max(y)
            pad = max(1.0, 0.05 * (hi - lo))
            ax.set_ylim(lo - pad, hi + pad)
        ax.set_title(f"{title}   [{reader.status}, {count} samples, {rate['hz']:.0f} Hz]", fontsize=10)
        return (line,)

    try:
        if args.save:
            time.sleep(args.duration)
            update(None)
            fig.savefig(args.save, dpi=100)
            print(f"saved {args.save} ({reader.snapshot()[2]} samples, {reader.status})")
        else:
            _anim = FuncAnimation(fig, update, interval=interval_ms, cache_frame_data=False)
            plt.show()
    except KeyboardInterrupt:
        pass
    finally:
        reader.stopped.set()


if __name__ == "__main__":
    main()
