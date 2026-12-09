# polaris

*polaris* is a general-purpose, modular and versatile framework for facilitating small- to mid-scale data acquisition. In the *polaris* framework:

- user-specific functionalities (e.g. communicating to specific DAQ hardware and recording data) are implemented as *runtime dynamic loaded libraries* (DLL) referred to as modules;
- each module is launched as a separate thread for fast and efficient multi-tasking;
- *polaris* framework acts as a common platform that coordinates the transition of user modules throughout different phases of DAQ, and the communication between them.

If this program is used in your experiment, please cite the following work: *Suerfu, B., 2018. Polaris: a general-purpose, modular data acquisition framework. Journal of Instrumentation, 13(12), p.T12004.*

## Requirements

*polaris* is based on Linux OS and Linux API.
Library dependence is minimal: in addition to standard C++ libraries, it requires pthread and libdl (for loading modules at runtime) at the least. 
Configuration files are parsed with the header-only [toml11](https://github.com/ToruNiina/toml11) library, which CMake downloads automatically if it is not installed.

If inter-process/inter-host communication is needed, the default interface module is Linux socket.
However user can easily implement an interface module that utilizes other socket libraries.

Real-time graphics (demo2) are implemented in Python: *polaris* streams data through its socket interface module (plrsModuleInterface) to `demo2/live_plot.py`, which plots it with matplotlib. This needs Python 3.11+ (or `pip install tomli` for older versions) and matplotlib; ROOT is no longer required.


# Getting Started

## Obtaining the source code

To get a copy of *polaris*, open terminal and run:
```
    git clone https://github.com/suerfu/polaris
```

## Compiling

Requirements: a C++11 compiler and CMake 3.14 or newer. The TOML parser (toml11) is used if it is installed, otherwise CMake downloads it automatically.

From the *polaris* directory:
```
    cmake -S . -B build
    cmake --build build -j
```

(`mkdir build; cd build; cmake ..; make` works as well.) The default build type is Release; add `-DCMAKE_BUILD_TYPE=Debug` for a debug build.
To run the unit tests:
```
    ctest --test-dir build
```

## Installing
```
    sudo cmake --install build          # or: cd build; sudo make install
```
This installs into `/usr/local`:
```
    /usr/local/bin/polaris                 main program
    /usr/local/bin/polaris-cfg2toml        converter for old .cfg configuration files
    /usr/local/lib/libpolaris.so*          polaris library
    /usr/local/include/polaris/            headers for writing modules
    /usr/local/lib/cmake/polaris/          CMake package files
```
`polaris` can be run right away: it finds libpolaris relative to its own location, so no `LD_LIBRARY_PATH` is needed (when installing as root, `ldconfig` is also run so that module libraries linked with `-lpolaris` find it).

To install somewhere else, e.g. without root access:
```
    cmake --install build --prefix $HOME/.local
```
To uninstall what was installed from a build directory:
```
    sudo cmake --build build --target uninstall
```
Notes:
  * `ldconfig` is run only when installing as root into the real filesystem. Disable it with `-DPOLARIS_RUN_LDCONFIG=OFF`; it is skipped automatically for staged installs (`DESTDIR=/tmp/stage cmake --install build`), e.g. when packaging.
  * The whole sequence in one line: `cmake -S . -B build && cmake --build build -j && sudo cmake --install build`.

### Upgrading from an older installation

Installing over an older polaris (version 1.x, which used the old .cfg configuration format) overwrites its files, but one file from the old CMake package is left behind. It is harmless, but can be removed:
```
    sudo rm -f /usr/local/lib/cmake/polaris/polarisTargets-noconfig.cmake
```
Old configuration files must be converted to TOML with `polaris-cfg2toml` (see *Converting old .cfg files* below), and modules built against the old headers should be recompiled.

### Using polaris from another CMake project

Modules can be built with CMake against an installed polaris:

```cmake
find_package(polaris 2.0 REQUIRED)
add_library(mymodule SHARED src/MyModule.cpp)
target_link_libraries(mymodule PRIVATE polaris::polaris)
```

For a non-standard install location pass `-DCMAKE_PREFIX_PATH=/path/to/prefix`.


## Running polaris

The syntax for running *polaris* main program is:
```
    polaris --cfg config-file.toml --foo bar0 bar1
```
where config-file.toml (a [TOML](https://toml.io) file) contains information about
1. where to find the libraries containing user modules, and
2. custom parameters passed to the user modules.

Modules should be created by inheriting from polaris state machine class (`plrsStateMachine`) such that all modules consistently and coherently follow a number of global rules.

Additional arbitrary arguments can be passed along through the commandline interface. 
In the above case, the additional argument is equivalent to the following lines in the config file
```
    [cmdl]
    foo = ["bar0", "bar1"]
```
and is accessed as `/cmdl/foo`.
These values (bar0, bar1) are stored as an array of strings and transformed depending on the type of the data by different Get methods. 
For details, please refer to the section [Writing Configuration Files](#writing-configuration-files) below.

### Overriding the configuration file from the commandline

Any parameter of the configuration file can be changed for one run with `--set KEY=VALUE` (short form `-s`), without editing the actual configuration file:
```
    polaris --cfg daq.toml --set module.daq.sample_interval=5000 module.recorder.enable=false
    polaris --cfg daq.toml -s /module/daq/board0/address=0xEE000000 -s 'module.daq."board*".enable=true'
```
* KEY is a TOML dotted key (`module.daq.board0.address`) or a path (`/module/daq/board0/address`).
* Quote key parts that are not plain words, as in TOML: `module.daq."board*".enable`.
* VALUE is read as a TOML value, so it keeps its type: `5000`, `0xEE000000`, `1.5`, `true`, `"text"`, `[1, 2, 3]`.
* Text that is not valid TOML is taken as a string, so `label=NaI-anode` needs no TOML quotes.
* A value with spaces must be one shell word: `--set 'label=NaI anode'`.
* An inline table such as `--set 'module.daq.board1={enable = true, address = 0xEF000000}'` creates a table, or adds/replaces those keys in an existing one.
* Overrides are applied after all configuration files (and their includes), in commandline order, and replace the value of the file.
* One `--set` takes every `KEY=VALUE` that follows it, up to the next option starting with `-`, so it is not needed in front of each override (repeating it works too):
```
    polaris --cfg daq.toml --set module.daq.sample_interval=5000 \
                module.recorder.enable=false /module/daq/board0/address=0xEE000000 -t 60
```

In this example, all three are overrides and `-t 60` is a separate option.
Every word after `--set` is taken as an override, and a word without `=` is an error, so place other arguments elsewhere.
* Setting a parameter that is not in the configuration file prints a warning, since it is usually a misspelled name.
* Replacing a table by a plain value, or using a parameter as a table, is an error and polaris does not start.
* The overrides are appended as comments to the configuration text returned by `ConfigParser::GetConfigFileTxt()`, so that output files that store the configuration also record them. They are kept under `/cmdl/set` as well.

Modules can apply overrides themselves with `ConfigParser::Override("KEY=VALUE")`.

### Time allowed for state changes

When the state changes (initialize, configure, start/stop a run, ...), the controller waits until every module has reached the new state.
If a module takes longer than the state time-out, polaris reports `Time out error: not all modules reached state ...` and stops.
The default is 30 seconds. Modules that need longer, e.g. to configure many hardware boards, can be given more time at the top level of the configuration file (before any `[table]`):
```
    state_timeout = 120     # seconds
```
or on the commandline, which takes precedence over the file:
```
    polaris --cfg daq.toml --state-timeout 120
```
A module can also extend the time-out itself while it is making progress, see [Watchdog timer](#watchdog-timer).

### Commands during a run

Unless `--no-input` is given, the following commands can be typed in the terminal:
```
    quit, q      stop the run and exit (see below)
    pause        pause the run (modules get Pause())
    resume       resume a paused run (modules get Resume())
    stat         print the state of polaris and the status of every module
    buff         print how many pointers are waiting in each module's buffer
```

A command of the form `/module-name/command` is sent to that module instead. The module
receives it by overriding `CommandHandler()` and calling `PullCommand()` there.
Each line typed is one command, so a module command can have arguments: `/netdaq/rate 500`
gives `rate 500` to the module `netdaq`.

### Stopping polaris

A run ends when the time given with `-t` has passed, when `quit` (or `q`) is typed in the terminal, or with Ctrl+C.
With `--no-input` (no keyboard commands, e.g. for unattended runs) only `-t` and Ctrl+C remain.

polaris exits with status 0 when the run ended normally (including `-t`, `quit` and Ctrl+C) and 1 when it stopped because of an error, so scripts can check `$?`.

`-t` is live time: time spent paused (`pause` / `resume`) is not counted.
It is measured with a monotonic clock, so changes of the system clock (NTP, suspend/resume) do not shorten or lengthen the run.
Modules can read it with `ctrl->GetLiveTime()` (seconds);

`ctrl->GetTimeStamp()` remains the wall-clock time for dating events and files.

Ctrl+C does not kill polaris immediately: like `quit`, it stops the run, lets every module finish (PostRun, Deconfigure, ...) and closes the output files, then polaris exits normally.
The same happens for `kill <pid>` (SIGTERM) and when the terminal is closed (SIGHUP). 
If the stop itself hangs, a second Ctrl+C ends the program immediately, without cleanup.

Modules do not need to do anything for this.
The signals are received by a dedicated thread, so system calls in module threads are never interrupted (no `EINTR`) by Ctrl+C.
Modules should not install their own handlers for these signals.

# Creating Custom Module

Every custom module must inherit from `plrsStateMachine` object to make sure everything is coherent and consistent in terms of 
1. state transition and
2. inter-module communication.

The module library must also export two C functions so that polaris can create and destroy the module by the name given as `fcn` in the configuration file (see `demo1/include/RandomWalkDAQ.h`):
```c++
extern "C" MyModule* create_MyModule( plrsController* c ){ return new MyModule(c); }
extern "C" void destroy_MyModule( MyModule* p ){ delete p; }
```

## State transition
*polaris* uses finite-state-machine (FSM) architecture: the state of the system must be one of (NULL, INIT, CONFIG, RUN, RUN_PAUSE, END, ERROR). 
Users specify what the module should be doing at each transition and in each state by overriding the following functions, all of which are optional:

| Function | Called when |
|---|---|
| `Initialize()`   | NULL → INIT, after the module is loaded |
| `Configure()`    | INIT → CONFIG, e.g. to read parameters and configure the hardware device |
| `PreRun()`       | CONFIG → RUN, at the start of a run |
| `Run()`          | repeatedly, as long as the state is RUN |
| `Pause()`        | once, when the run is paused (`pause`) |
| `Idle()`         | repeatedly, while the run is paused |
| `Resume()`       | once, when the run is resumed (`resume`) |
| `PostRun()`      | RUN → CONFIG, at the end of the run, **also when the run ends with an error** (e.g. to stop the hardware) |
| `Deconfigure()`  | CONFIG → INIT |
| `Deinitialize()` | INIT → END, before the module is unloaded |
| `CommandHandler()` | repeatedly during the run, to process commands sent to the module |

The FSM architecture ensures that multiple different modules have well-defined behaviors at each stage of the program execution. 
For example, by implementing the Configure() method, a run is never started without first configuring the device.

## State vs Status

*polaris* distinguishes *State* from *Status*: although both have the same set of values, *State* is a global property that indicates **which state *polaris* wants you to go to** while *Status* is a local property that indicates **which state the user module is currently in**. *State* is obtained by each module by 
```c++
DAQSTATE GetState()
```
Since *State* is a global property, it cannot be set by user modules. When one of the functions above returns, the framework sets the module's *Status* to the new state, so a module does not need to report success. 
A module reports a failure by setting its status to *ERROR*:
```c++
void SetStatus( DAQSTATE state )
```
For example:
```c++
void Configure(){
    if( !OpenDevice() ){
        Print( "failed to open device\n", ERR );
        SetStatus( ERROR );
        return;
    }
    // configure your device
}
```
If a module reports *ERROR*, or does not reach the target state within the state time-out (see [Time allowed for state changes](#time-allowed-for-state-changes)), the global state goes to *ERROR*: polaris prints `Error in module(s): <names>, stopping` (or the time-out message), every module that was running gets `PostRun()`, then `Deconfigure()` and `Deinitialize()`, output files are closed and polaris exits with status 1.

An exception thrown out of any of the functions above is treated the same way: it is reported as `<module> : exception in <function>: <what>`, the module goes to *ERROR* and polaris shuts down normally instead of aborting.

`Run()` is called again and again while the state is *RUN*, so it should handle one event (or a few) and return. If it does loop by itself, it must check that the global *State* is still *RUN* between successive events, so that a stop or pause takes effect:
```c++
void Run(){
    while( GetState()==RUN ){
        // Acquire your data and process events
    }
}
```

## Watchdog timer

The state time-out (see [Time allowed for state changes](#time-allowed-for-state-changes)) is implemented as a watchdog timer in the controller.
At every state change, the controller sets the watchdog to the current time plus the state time-out, and then waits for all modules to reach the new state.
If the watchdog expires first, polaris reports a time-out error and stops.
The watchdog is only active during state changes, i.e. while `Initialize()`, `Configure()`, `PreRun()`, `PostRun()`, `Deconfigure()` or `Deinitialize()` are running, and not during `Run()`.

A module whose state change takes a long time, or a variable amount of time, can extend the watchdog while it is making progress instead of requiring a large `state_timeout` for every run.
The following functions of the controller are available to modules through `ctrl`:
```c++
void UpdateWDTimer( unsigned int n = 2 )    // if fewer than n seconds are left, add n seconds
unsigned int GetWDRemainingTime()           // seconds left before the watchdog expires, 0 if expired
unsigned int GetWDTimer()                   // time at which the watchdog expires, in GetSteadyTime() seconds
static unsigned int GetSteadyTime()         // seconds of a monotonic clock
```
For example, a module that configures many boards can extend the watchdog after each board, so that the state change fails only if a single board takes too long:
```c++
void Configure(){
    for( auto& board : boards ){
        board.Configure();          // takes a few seconds each
        ctrl->UpdateWDTimer( 10 );  // at least 10 more seconds for the next board
    }
}
```
Notes:
  * `UpdateWDTimer( n )` only adds time when fewer than `n` seconds are left, so calling it often does not accumulate time: the remaining time stays below about `2n` seconds.
  * The watchdog counts whole seconds of a monotonic clock, so changes of the system time do not affect it.
  * An expired watchdog cannot be extended: once the time-out error is reported, polaris goes to *ERROR*.
  * `GetWDRemainingTime()` is only meaningful during a state change, and returns 0 once the watchdog has expired.
  * The functions can be called from any module thread: the watchdog is atomic, and extensions by several modules at the same time are not lost.

## Inter-module Communication

Frequently during data acquisition, different modules need to communicate to each other or pass data along. 
One example is once data is acquired by DAQ module, data should be passed on to recorder objects to write to disk, then optionally data can be passed to graphics object for visualization. 
For fast DAQ, copying large amount of data is not efficient, therefore one should be using pointers to data buffer instead.

When each user module is created, *polaris* framework allocates a FIFO circular buffer for every module which is used to store pointers to data. 
The FIFO buffer has no fixed size: when new pointers are pushed in when the buffer is full, it simply grows in size without losing current pointers.

Buffers are accessed by each module using
```c++
void* PullFromBuffer()
void* PullFromBuffer( DAQSTATE st )
```
The first function pulls a general pointer from the module's own FIFO buffer and returns immediately; if the buffer is empty, it returns 0. 
The second one waits for data as long as the global state is `st` (e.g. `RUN`), and returns 0 when the state changes. 
Since the framework does not know what data type the user is using, the pointer is of type void and the user has to cast it to their own data type.

Once done with the resources pointed to by the pointer, the pointer should be passed on to the next module in line. 
This is done by
```c++
int PushToBuffer( unsigned int ID, void* ptr )
```
This will give the pointer to the module with the specified ID. The ID of a module is looked up from its name with the controller:
```c++
int id = ctrl->GetIDByName( module_name );    // -1 if there is no such module
```
and a module's own ID (to put pointers into its own buffer) is `GetID()`. 
The name of the module to pass data to is usually given in the configuration file. 
By convention the demos use the keys `next` (or `next_module`) and `prev` (or `prev_module`), and look up the ID in `Configure()`:
```toml
[module.daq]
next = "recorder"

[module.recorder]
next = "daq"        # give the memory back to daq
```
```c++
void Configure(){
    string next = GetConfigParser()->GetString( "/module/"+GetModuleName()+"/next", "" );
    next_addr = ctrl->GetIDByName( next );
    if( next_addr<0 )
        next_addr = GetID();     // loop back to itself
}
```
These keys have no special meaning to polaris; any other way of specifying the data flow works as well.

## Waiting without using the CPU

A module that polls its buffer in `Run()` should not spin at 100% CPU while there is no data. `plrsBackoff` (`#include "plrsBackoff.h"`) waits adaptively: it only yields the CPU for the first ~50 µs, then sleeps 10, 20, 40 ... µs up to 1 ms, and goes back to the fast phase as soon as data arrives:
```c++
plrsBackoff idle;    // class member

void Run(){
    void* p = PullFromBuffer();
    if( p ){
        Process( p );
        PushToBuffer( next_addr, p );
        idle.Reset();
    }
    else
        idle.Wait();
}
```
`PullFromBuffer( RUN )` uses the same waiting internally.

# Network DAQ: taking data from another computer

Sometimes the hardware is read out by another computer: an embedded board in the detector
hall, a PC with a USB digitizer, a crate controller. polaris can take its data over the
network. In this chapter that computer is called the **node**.

- The node runs a small program (any language) that reads out the hardware and listens on a
  TCP port.
- In polaris, the built-in module `plrsModuleNetDAQ` connects to the node, starts and stops it
  together with the polaris run, and receives its data.
- The events are passed on to other modules like those of any DAQ module; the built-in
  `plrsNetRecorder` writes them to a file.

```
   node (other computer)                         polaris
  +----------------------+   commands    +-----------------+     +-----------------+
  | your program         | <------------ | plrsModuleNetDAQ| --> | plrsNetRecorder |
  | (e.g. netdaq_node.py)| ------------> |    (netdaq)     | <-- |   (recorder)    |
  +----------------------+  data (TCP)   +-----------------+     +-----------------+
                                               events go to the recorder and back
```

Everything needed is in this repository:

| file | what it is |
|---|---|
| `include/plrsNetProtocol.h` | the protocol (message format) and the event structure `plrsNetEvent` |
| `src/plrsModuleNetDAQ.cpp` | the polaris module that talks to the node |
| `src/plrsNetRecorder.cpp` | the recorder that writes the events to a file |
| `tools/netdaq_node.py` | a node in Python, to adapt to your hardware; also a simulated digitizer and a file reader (installed as `polaris-netdaq-node`) |
| `demo3/demo3.toml` | example configuration |
| `tools/test_netdaq.py` | the tests (`ctest --test-dir build -R netdaq`) |

## Quick start (everything on one computer)

The Python node, run as a program, simulates a digitizer sending waveforms. In one terminal:
```
cd demo3
python3 ../tools/netdaq_node.py serve --port 7000
```
In another:
```
cd demo3
polaris --cfg demo3.toml --output run.dat -t 10
```
polaris connects, configures the simulated digitizer, takes data for 10 seconds and stops it:
```
    netdaq : connected to localhost:7000 (simulated digitizer)
    netdaq : node configured: 200 events/s, 1000 samples
    netdaq : node: run started, 200 events/s
    ...
    netdaq : run stopped on the node: 2003 events sent
    netdaq : received 2003 events, 4030036 bytes
    recorder : recorded 2003 events, 4030036 bytes
```
During the run, try `/netdaq/status` and `/netdaq/rate 500` in the polaris terminal, or `pause`
and `resume`. Afterwards:
```
python3 ../tools/netdaq_node.py dump run.dat
```
To use two computers, start the node on the other one and set `host` in `demo3.toml` to its
address.

## Configuration

```toml
[module.netdaq]
fcn = "plrsModuleNetDAQ"        # built into libpolaris: no lib needed
enable = true
host = "192.168.1.20"           # node address (name or IP)
port = 7000                     # node port
next = "recorder"               # module that receives the events

buff_depth = 200                # number of event buffers
max_event_size = 65536          # largest event in bytes

# Settings for the node, sent to it before every run (see "Configuring the node")
[module.netdaq.remote]
rate = 200
samples = 1000

[module.recorder]
fcn = "plrsNetRecorder"
enable = true
output = "run.dat"              # --output on the commandline takes precedence
```

### plrsModuleNetDAQ parameters

| parameter | default | meaning |
|---|---|---|
| `host` | (required) | address of the node; `hostname` is accepted as well |
| `port` | (required) | TCP port of the node |
| `next` | none | module that receives the events (`next_module` also works). Without a valid one, polaris warns and the events are received and thrown away. |
| `buff_depth` | 100 | number of event buffers in circulation (see "Speed and memory") |
| `max_event_size` | 1048576 | bytes allocated per buffer. A larger event is an error. |
| `connect_timeout` | 5 | seconds to wait for the connection to the node |
| `reply_timeout` | 10 | seconds to wait for the node to answer a command |
| `stop_timeout` | 30 | the same for STOP, during which the node may still be sending data |
| `keepalive` | 5 | after this many seconds without any message, polaris pings the node; if the node does not answer within as many seconds again, the run stops with an error. 0 turns it off. |
| `remote_config_file` | none | send the contents of this file to the node instead of the `[module.<name>.remote]` table |

All the time-outs are the module's own: while it waits, polaris' state time-out
(`state_timeout`) does not apply. Memory used: `buff_depth` x `max_event_size` (200 x 64 KiB
= 12.5 MiB above), allocated when configuring.

### plrsNetRecorder parameters

| parameter | default | meaning |
|---|---|---|
| `output` | none | output file (`file` also works). `--output` or `--file` on the commandline take precedence. Without any, events are only counted. |
| `next` | back to the sender | module to pass the events on to after writing them. By default each event goes back to the `plrsModuleNetDAQ` it came from. |
| `eor_timeout` | 60 | seconds to wait at the end of the run for the last events (see "End of a run"). Keep it longer than `stop_timeout`. |

## What happens during a run

polaris drives the node; the node only answers. At each polaris state change the module sends
a command:

| polaris | command sent | what the node should do |
|---|---|---|
| Configure | HELLO | answer with its name (shown in the log) |
| | CONFIGURE | apply the settings (see below) |
| PreRun (run starts) | START | start acquiring; from now on send each event as a DATA message |
| `pause` typed | PAUSE | stop sending until RESUME. A node that cannot pause may refuse; polaris then only warns and keeps receiving. |
| `resume` typed | RESUME | continue |
| `/netdaq/<text>` typed | USER | anything you like, e.g. `/netdaq/rate 500`; the node's answer is printed |
| nothing received for `keepalive` s | PING | answer, to show it is alive |
| PostRun (run ends) | STOP | stop, send the remaining events, **then** answer |
| Deconfigure | BYE | nothing; polaris closes the connection |

The node answers each command with **ACK** (done) or **NAK** (refused), both with an optional
text message. A NAK of HELLO, CONFIGURE, START or STOP stops polaris with an error showing the
message, for example:
```
    netdaq : Error: the node refused START: high voltage is off
```
At any time, the node may also send **LOG** messages, which polaris prints (`netdaq : node:
...`).

At the end of each run the module prints statistics:
```
    netdaq : received 2003 events, 4030036 bytes, 2 missing according to the sequence numbers
```
(the last two parts appear only when not zero.) "missing" counts holes in the node's event numbering (the node skipped events); "dropped" counts
events rejected by `AcceptEvent()` or received after STOP when no buffer was free.

### When something goes wrong

Every problem stops polaris the normal way: all modules run PostRun and Deconfigure, files are
closed, and polaris exits with status 1.

| situation | message |
|---|---|
| node not running, wrong address or port, firewall | `cannot connect to <host>:<port>: Connection refused` (or `Connection timed out` after `connect_timeout`) |
| node refuses a command | `the node refused <COMMAND>: <its message>` |
| node does not answer a command | `no reply from the node to <COMMAND> within N s` |
| node program ends or crashes, network cable unplugged | `the node closed the connection`, or after `keepalive`: `no answer from the node for N s` |
| event larger than `max_event_size` | `event of N bytes is larger than max_event_size = M` |
| something else listening on the port | `protocol error: bad magic number from the node (not a polaris node?)` |
| node built for another protocol version | `protocol error: node uses protocol version N, polaris 1` |

A refused USER, PAUSE or RESUME command only prints a message; the run continues.

### End of a run

When the run ends, the node may still have events in its buffers. They are not lost:

1. polaris sends STOP. The node stops, sends its remaining events, then answers ACK.
2. Until the ACK arrives, `plrsModuleNetDAQ` keeps receiving and passes the events on.
3. After the ACK it sends an *end-of-run marker* (an empty event with
   `flags = plrsNetEvent::END_OF_RUN`) down the chain.
4. `plrsNetRecorder` keeps writing in its PostRun until the marker has arrived (at most
   `eor_timeout` seconds), so these last events are in the file too.

A module of your own that must see every event should do the same (see "Processing the events
in polaris").

## Configuring the node

Everything in `[module.<name>.remote]`, sub-tables included, is sent to the node with
CONFIGURE before each run. It is sent as TOML, one `key = value` per line, with the values
written as in the file (strings quoted, arrays on one line, comments removed) and sub-tables
as dotted keys:

```toml
[module.netdaq.remote]                  # the node receives:
rate = 200                              #   rate = 200
label = "NaI anode"                     #   label = "NaI anode"
channels = [0, 2]                       #   channels = [0, 2]
serial = "0123"                         #   serial = "0123"
                                        #   ch0.threshold = 20
[module.netdaq.remote.ch0]              #   ch0.filter.type = "trapezoid"
threshold = 20
[module.netdaq.remote.ch0.filter]
type = "trapezoid"
```

The text is a valid TOML document, so any TOML library reads it. The Python node gives it to
`on_configure()` as a dictionary with the types kept:
```python
{"rate": 200, "label": "NaI anode", "channels": [0, 2], "serial": "0123",
 "ch0": {"threshold": 20, "filter": {"type": "trapezoid"}}}
```

Notes:
* `--set` works for these settings like for any other: `polaris --cfg daq.toml --set
  module.netdaq.remote.rate=500`.
* `plrsNetRecorder` stores the whole polaris configuration, the node's settings and any
  `--set` included, at the beginning of the output file, so each file records how the node was
  configured.
* If the node has a configuration format of its own, give `remote_config_file = "node.cfg"`:
  the contents of that file are sent as they are, instead of the table.
* In your own modules, `ConfigParser::GetTOML( "/module/netdaq/remote/rate" )` returns a
  parameter in the same form.

## Processing the events in polaris

The module passes each event to `next` as a pointer to a `plrsNetEvent`
(`#include "plrsNetProtocol.h"`):

```c++
struct plrsNetEvent{
    enum { END_OF_RUN = 1 };
    uint32_t flags;     // END_OF_RUN for the end-of-run marker, otherwise 0
    uint32_t sequence;  // event number given by the node (1, 2, 3, ... in each run)
    uint32_t size;      // bytes of data
    uint32_t capacity;  // bytes allocated (max_event_size)
    int      source;    // module ID of the plrsModuleNetDAQ that received it
    uint64_t time_ms;   // polaris time (GetMSTimeStamp) when it was received
    char*    data;      // the event exactly as the node sent it
};
```

polaris does not look at `data`: its format is whatever you agreed with the node. The buffers
belong to `plrsModuleNetDAQ` and must come back to it. The last module of the chain gives each
event back to `ev->source` (or passes it on to another module that does). A module that
decodes the events, for example waveforms in the format of the simulated digitizer
(`u64 time_ns, u32 n, n x u16 samples`):

```c++
#include <cstring>
#include <string>
#include "plrsStateMachine.h"
#include "plrsBackoff.h"
#include "plrsNetProtocol.h"

class WaveformAnalysis : public plrsStateMachine {
public:
    WaveformAnalysis( plrsController* c ) : plrsStateMachine( c ){}
protected:
    void Configure(){}

    void Run(){
        if( !ProcessOne() )
            idle.Wait();
    }

    void PostRun(){
        // keep going until the end-of-run marker: the last events of the node arrive now
        while( !end_of_run && GetStatus()!=ERROR ){
            if( !ProcessOne() )
                idle.Wait();
        }
        end_of_run = false;
        if( n_events>0 )
            Print( "analyzed "+std::to_string( n_events )+" events, mean minimum "+
                   std::to_string( sum_min/n_events )+" ADC\n", INFO );
        n_events = 0;
        sum_min = 0;
    }

    bool ProcessOne(){
        plrsNetEvent* ev = reinterpret_cast<plrsNetEvent*>( PullFromBuffer() );
        if( ev==0 )
            return false;
        idle.Reset();
        if( ev->flags & plrsNetEvent::END_OF_RUN )
            end_of_run = true;
        else if( ev->size>=12 ){
            uint32_t n;
            memcpy( &n, ev->data+8, 4 );
            if( 12+2*uint64_t(n)<=ev->size ){
                const uint16_t* samples = reinterpret_cast<const uint16_t*>( ev->data+12 );
                uint16_t lo = 0xffff;
                for( uint32_t i=0; i<n; ++i )       // e.g. the smallest sample
                    lo = samples[i]<lo ? samples[i] : lo;
                sum_min += lo;
                ++n_events;
            }
        }
        PushToBuffer( ev->source, ev );     // give the buffer back
        return true;
    }

private:
    plrsBackoff idle;
    bool end_of_run = false;
    unsigned long n_events = 0;
    double sum_min = 0;
};

extern "C" WaveformAnalysis* create_WaveformAnalysis( plrsController* c ){ return new WaveformAnalysis(c); }
extern "C" void destroy_WaveformAnalysis( WaveformAnalysis* p ){ delete p; }
```

As written, it is the last module of the chain (`next = "analysis"` in netdaq). To analyze and
then record, chain `netdaq` -> `analysis` -> `recorder`: look up the recorder in Configure()
(`next_addr = ctrl->GetIDByName( "recorder" )`) and push each event there instead of to
`ev->source`, the end-of-run marker included. The recorder writes it and gives it back to
`ev->source`. In a real module, also limit the wait in PostRun (`plrsNetRecorder` gives up
after `eor_timeout` seconds) so that a node failure cannot hang the end of the run.

To check events as they arrive, without a separate module, derive from `plrsModuleNetDAQ` and
override
```c++
virtual bool AcceptEvent( plrsNetEvent* ev );   // return false to drop the event
```
`RemoteConfig()` can be overridden as well, to build the CONFIGURE text in another way.

**Several nodes.** Configure one `plrsModuleNetDAQ` per node, with different names and
addresses, all with `next = "recorder"`. Each node is started and stopped with the run, and
the recorder writes all events into one file (interleaved) and gives each back to the module it
came from. To tell the nodes apart, use `ev->source` (the module ID, see
`ctrl->GetIDByName()`) in your own module.

## The output file

`plrsNetRecorder` writes the events in the same message format as the network (see "The
protocol"):

1. one CONFIGURE message containing the polaris configuration of the run (as text),
2. one DATA message per event: a 16-byte header with the node's event number in the
   `sequence` field, then the event data exactly as the node sent it.

Reading it in Python:
```python
import sys; sys.path.insert(0, "/path/to/polaris/tools")
import netdaq_node as nd

for ftype, sequence, payload in nd.read_file("run.dat"):
    if ftype == nd.CONFIGURE:
        print(payload.decode())                 # the configuration of the run
    elif ftype == nd.DATA:
        ...                                     # decode payload in your agreed format
```
or for a summary: `python3 tools/netdaq_node.py dump run.dat`. In other languages, read
16-byte headers and skip or read `length` bytes after each (see below).

## Writing the program on the node

### In Python

`tools/netdaq_node.py` handles the network and the protocol. Copy it to the node (it needs
only Python 3; Python 3.11 or newer to read the configuration with `tomllib`, older versions
use a simpler built-in reader), derive a class from `Node` and fill in what your hardware
needs:

```python
import sys
sys.path.insert(0, "/path/to/netdaq_node.py's/directory")
from netdaq_node import Node, Refused


class MyDigitizer(Node):
    name = "my digitizer"                   # sent in the answer to HELLO

    def on_configure(self, config):         # config: dict from [module.<name>.remote]
        self.dev = open_device(config.get("address", "/dev/usb0"))
        if self.dev is None:
            raise Refused("device not found")       # polaris stops with this message
        self.dev.set_threshold(config["ch0"]["threshold"])
        return "configured"                         # optional text, shown in polaris

    def on_start(self, info):               # info: {"run_start": unix time}
        self.dev.arm()

    def acquire(self):                      # called again and again during the run
        event = self.dev.read(timeout=0.01) # must not block long: see below
        if event is None:
            return None                     # nothing yet
        return event.to_bytes()             # bytes = one event (a list of bytes = several)

    def on_stop(self):
        self.dev.disarm()
        for event in self.dev.read_remaining():     # flush: sent before the ACK of STOP
            self.send_data(event.to_bytes())
        return "stopped"

    def on_command(self, text):             # /netdaq/<text> typed in polaris
        if text.startswith("threshold "):
            self.dev.set_threshold(int(text.split()[1]))
            return "threshold changed"
        raise Refused("unknown command " + text)

    def on_disconnect(self):                # polaris is gone (end, error, network)
        self.dev.disarm()


MyDigitizer(port=7000).serve_forever()
```

What you can override, all optional:

| method | called when | return / raise |
|---|---|---|
| `on_hello(text)` | polaris connects (`text` = "polaris 2.0.0") | text identifying the node (default: `name`) |
| `on_configure(config)` | before each run, with the settings as a dict | optional text; `raise Refused(msg)` to refuse |
| `on_start(info)` | run starts | as above |
| `acquire()` | repeatedly while running and not paused | `bytes` (one event), list of `bytes`, or `None` |
| `on_stop()` | run ends | as above; send remaining events with `self.send_data()` first |
| `on_pause()`, `on_resume()` | `pause` / `resume` typed in polaris | as above |
| `on_command(text)` | `/<module>/<text>` typed in polaris | text shown in polaris; `Refused` for an error |
| `on_disconnect()` | polaris has closed the connection, or it broke | |

and use:

| | |
|---|---|
| `self.send_data(payload)` | send one event (numbered automatically 1, 2, 3, ... in each run) |
| `self.log(text)` | print a message in polaris' log |
| `self.config` | the settings of the last CONFIGURE |
| `Node(port=7000, bind="", verbose=True)` | `bind` = address to listen on (default: all network interfaces); `verbose` prints the commands received |

How the node runs:
* One thread. Between two calls of `acquire()` it checks for commands, so **`acquire()` must
  return quickly** (within ~10 ms) even when there is no data. If it blocks, commands such as
  STOP wait, and if it blocks longer than `keepalive`, polaris decides the node is dead.
* One polaris at a time. When polaris disconnects, the node stops the run if needed
  (`on_stop()`, then `on_disconnect()`) and waits for the next connection. It keeps running
  between polaris runs, so start it once.
* The node accepts commands in any order and does not check that, e.g., CONFIGURE came before
  START: polaris always sends them in the right order.
* Python limits the data rate to roughly tens of MB/s, depending on the computer and on how
  the events are built. Above that, write the node in C or C++.

### In another language

The protocol is simple enough to implement in any language with TCP sockets. A C or C++ node
can include `plrsNetProtocol.h` (it does not depend on the rest of polaris) for the constants
and `plrsNet::Encode()` / `plrsNet::Decode()`.

## The protocol

The node listens on a TCP port; polaris connects. Every message in both directions is a
**16-byte header** followed by `length` bytes of payload. All numbers are little-endian.

| offset | size | field | value |
|---|---|---|---|
| 0 | 4 | magic | `0x53524C50` (the bytes `P L R S`) |
| 4 | 2 | version | 1 |
| 6 | 2 | type | see below |
| 8 | 4 | length | payload size in bytes, may be 0 |
| 12 | 4 | sequence | commands: number chosen by polaris, repeated in the answer. DATA: the node's event number |

Message types:

| type | name | direction | payload |
|---|---|---|---|
| 1 | HELLO | polaris -> node | text `polaris <version>` |
| 2 | CONFIGURE | polaris -> node | the settings as TOML text (see "Configuring the node") |
| 3 | START | polaris -> node | text `run_start = <unix time>` |
| 4 | STOP | polaris -> node | empty |
| 5 | PAUSE | polaris -> node | empty |
| 6 | RESUME | polaris -> node | empty |
| 7 | PING | polaris -> node | empty |
| 8 | USER | polaris -> node | the text typed after `/<module>/` |
| 9 | BYE | polaris -> node | empty; no answer, polaris closes the connection |
| 0x81 | ACK | node -> polaris | optional text; `sequence` = that of the command |
| 0x82 | NAK | node -> polaris | the reason, as text; `sequence` = that of the command |
| 0x90 | DATA | node -> polaris | one event, in your format |
| 0x91 | LOG | node -> polaris | text to print in polaris |

Rules for the node:
1. Answer every command except BYE with exactly one ACK or NAK carrying the command's
   `sequence`.
2. DATA and LOG may be sent at any time, also between a command and its answer (polaris matches
   answers by `sequence`). After STOP, send all remaining DATA *before* the ACK.
3. Number DATA messages 1, 2, 3, ... from START on; polaris reports holes in the numbering.
4. If polaris stops reading (its buffers are full), `send()` blocks: wait, do not throw data
   away. This is how polaris slows the node down without losing events.
5. A message, once started, must be complete within 10 seconds.

For example, polaris 2.0.0 connecting to a node called "my digitizer" (bytes in hex):
```
polaris -> node   50 4c 52 53  01 00  01 00  0d 00 00 00  01 00 00 00   "polaris 2.0.0"
                  magic        ver    HELLO  length 13    sequence 1
node -> polaris   50 4c 52 53  01 00  81 00  0c 00 00 00  01 00 00 00   "my digitizer"
                               ver    ACK    length 12    sequence 1
```
A whole run, as seen on the network:
```
polaris -> node   HELLO (seq 1)            node -> polaris   ACK (seq 1) "my digitizer"
polaris -> node   CONFIGURE (seq 2)        node -> polaris   ACK (seq 2)
polaris -> node   START (seq 3)            node -> polaris   ACK (seq 3)
                                           node -> polaris   DATA (seq 1), DATA (seq 2), ...
polaris -> node   STOP (seq 4)             node -> polaris   DATA ..., DATA (seq 2003), ACK (seq 4)
polaris -> node   BYE (seq 5)              (connection closed)
```

## Speed and memory

* polaris reads one event into one free buffer. When all `buff_depth` buffers are in use
  (the modules after it are slower than the node), it stops reading; TCP then makes the node
  wait. No event is lost, but the node must be able to wait (or buffer) meanwhile.
* Make `buff_depth` large enough to absorb short delays of the modules downstream, e.g. the
  recorder waiting for the disk: a few hundred events, or about one second of data.
* `max_event_size` must hold the largest event. Each buffer has this size, so do not make it
  much larger than needed.
* The network adds a little latency but no copying in polaris beyond receiving into the
  buffer.

## Security

The connection is neither authenticated nor encrypted, and anyone who can connect to the node's
port can control it. Use it on a trusted network (e.g. the DAQ network of the experiment), make
the node listen only on that network's interface (`Node(bind="192.168.1.20")` or `serve
--bind 192.168.1.20`), or go through an SSH tunnel: on the polaris computer
```
ssh -N -L 7000:localhost:7000 user@node-computer
```
then start the node with `--bind 127.0.0.1` and set `host = "localhost"` in polaris.

## Troubleshooting

* **`cannot connect ... Connection refused`**: the node program is not running, or listens on
  another port. Check with `nc -vz <host> <port>` from the polaris computer.
* **`cannot connect ... timed out`**: wrong address, or a firewall. On the node, open the port
  (e.g. `sudo ufw allow 7000/tcp`), and check that the node does not listen only on
  `127.0.0.1`.
* **`no reply from the node to START within 10 s`**: `on_start()` (or the node's equivalent)
  takes too long; increase `reply_timeout`. The same for STOP and `stop_timeout`.
* **`no answer from the node for N s`** during a run: the node's `acquire()` blocks for too
  long, or the node is overloaded. Make `acquire()` return sooner, or increase `keepalive`.
* **`end-of-run marker not received`** from the recorder: the netdaq module took longer than
  `eor_timeout` to stop; increase it (to more than `stop_timeout`).
* **Holes in the sequence numbers**: the node skipped events (polaris does not lose any); check
  the node.
* **Testing without hardware**: run `tools/netdaq_node.py serve` and point `host` at it; its
  settings `rate`, `samples`, `baseline`, `noise` and `amplitude` change the simulated data,
  and `refuse = "START"` (or another command) or `crash_after = 100` simulate failures.

# Writing Configuration Files

Polaris obtains much essential information via configuration files users specify. 
Configuration files use the [TOML](https://toml.io) format and should follow the following structure:

```toml
par0 = ["val0_0", "val0_1"]
    # These are global parameters (key value pairs), accessed as /par0.

# Tables under [module.<name>] are modules to be loaded from dynamic libraries.
[module.mod0]
    lib = "/path/to/library/libxxx.so"  # the shared library from where the module is loaded.
    fcn = "Function"                    # the name of the class object to be loaded from the library.
    enable = true                       # if set to false, it won't be loaded.
    next_module = "mod1"
        # the name of the next module in the data flow pipeline.
        # one can also use next instead of next_module as the key.
    prev_module = "mod2"
        # the name of the previous module in the data flow pipeline.
        # one can also use prev instead of prev_module as the key.
        # Note that above two parameters are completely voluntary and user is not obliged to use them.
    par1 = 42
        # User custom parameters.
        # This parameter will be accessed as GetXXX("/module/mod0/par1", default_value).
        # Depending on the type of data, XXX can be Int, Float, Double, String or Bool.
        # Default value is returned when trying to access a parameter that is not specified.
```

Notes on the format:
  * Comments start with # and may also follow a value on the same line.
  * Strings are quoted (`"..."`); numbers and `true`/`false` are not. Arrays are written as `[a, b, c]`.
  * Nested directories are TOML tables: `[module.mod0]` corresponds to the directory /module/mod0/.
  * Integers may be written in hex (`0xff`), octal (`0o17`) or binary (`0b101`); `_` may be used as a digit separator.
  * Getters convert types where it makes sense: `GetString` works on numbers, and `GetInt` works on numeric strings such as commandline values.
  * Another file can be merged into a table with `include = "other.toml"` (or an array of file names). Paths are relative to the including file, and keys written next to `include` take precedence.
  * Syntax errors are reported with file name, line and column, and polaris exits instead of running with a partial configuration.

## Converting old .cfg files

Configuration files in the old polaris format (`key : value,` and `dir { ... }`) can be converted with
```bash
    polaris-cfg2toml old.cfg              # writes old.toml (tools/cfg2toml.py in the source tree)
    polaris-cfg2toml *.cfg --recursive    # also converts files pulled in with $include
```
Values are typed (integers, floats, booleans, strings, arrays), comments are kept, and the result is checked by parsing it back. 
Problems the old parser silently accepted, such as a missing comma between two parameters, are reported as warnings.

## Example

The example modules of `demo1` (`demo1/lib/librandom.so`, also used by demo0 and demo2) are built together with polaris by `cmake --build build` (disable with `-DPOLARIS_BUILD_EXAMPLES=OFF`), and `ctest --test-dir build` runs demo0 and demo1 for two seconds each. 
`demo1` can also be built on its own against an installed polaris, which is the template for building your own modules:
```bash
    cmake -S demo1 -B demo1/build        # add -DCMAKE_PREFIX_PATH=<prefix> for a non-standard install
    cmake --build demo1/build
```
The configuration files load the library relative to the demo directory, so run polaris from there:
```
    cd demo1
    polaris --cfg demo1.toml --output foo.txt
```
which reads random numbers from `/dev/urandom` and increments/decrements the previous value depending on the evenness/oddness of the random number, therefore simulating 'random walk'.

The program can be stopped at any time by typing:
```
    quit ( or simply q)
```
in the terminal, or with Ctrl+C (see [Stopping polaris](#stopping-polaris)).

# Authors

* **Suerfu** - *Initial work* - https://github.com/suerfu

# License

This project is licensed under the MIT License - see the [LICENSE.md](LICENSE.md) file for details

