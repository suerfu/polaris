# demo2: real-time Python graphics

polaris generates a random walk and streams it over a socket; `live_plot.py`
plots it live with matplotlib.

```
daq (RandomWalkDAQ) -> recorder (RandomWalkRecorder) -> interface (plrsModuleInterface) -> daq
                                                              |
                                                         TCP / unix socket
                                                              v
                                                         live_plot.py
```

## Requirements
- polaris installed, and demo1 built (it is built together with polaris, or on its own with
  `cmake -S ../demo1 -B ../demo1/build && cmake --build ../demo1/build`): demo2 reuses its
  `librandom.so`.
- Python 3.11+ with matplotlib (`pip install matplotlib`). For Python < 3.11 also `pip install tomli`.

## Run
From this directory, in two terminals:

```
polaris --cfg demo2.toml
python3 live_plot.py demo2.toml
```

Either side can be started first: the plotter retries until polaris is listening.
`live_plot.py` reads the host, port and mode from `[module.interface]` in the same
`demo2.toml`, and plot settings (window size, labels, refresh period) from `[plot]`.

Other options:
- `python3 live_plot.py demo2.toml --save walk.png -d 5` collects data for 5 s and saves a
  snapshot without opening a window (useful over ssh).
- Set `hostname = "localhost"` in `[module.interface]` to make polaris connect to the plotter
  instead (start `live_plot.py` first; it then listens).
- Set `domain = "unix"` and `path = "/tmp/polaris.sock"` to use a unix socket.
- `--output walk.txt` on the polaris commandline also writes the walk to a file.
