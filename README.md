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

## Taking data from another computer (network DAQ)

When the hardware is read out by another computer (a "node": an embedded board, a PC with a
USB digitizer, ...), the built-in module `plrsModuleNetDAQ` connects to it over TCP, starts
and stops it together with polaris and receives its data. The node is the TCP server; polaris
connects to it.

```toml
[module.netdaq]
fcn = "plrsModuleNetDAQ"        # built into libpolaris, no lib needed
enable = true
host = "192.168.1.20"           # address and port of the node
port = 7000
next = "recorder"               # module receiving the events
buff_depth = 200                # events in flight
max_event_size = 65536          # bytes per event at most

[module.netdaq.remote]          # sent to the node when configuring (see below)
rate = 200

[module.recorder]
fcn = "plrsNetRecorder"         # writes the events to the --output file
enable = true
```

What happens at each state change:

| polaris | node receives | |
|---|---|---|
| Configure | HELLO, CONFIGURE | the `[module.<name>.remote]` table, or the file `remote_config_file` |
| PreRun | START | |
| Run | | sends DATA frames, one per event |
| pause / resume | PAUSE / RESUME | a node that cannot pause may refuse it; polaris only warns |
| `/netdaq/<text>` typed | USER | e.g. `/netdaq/rate 500`; the reply is printed |
| PostRun | STOP | the node sends its remaining data, then acknowledges |
| Deconfigure | BYE | |

The node answers every command with ACK or NAK (with a message). A NAK, no reply within
`reply_timeout` (10 s; `stop_timeout`, 30 s, for STOP), a broken connection or no sign of life
for twice `keepalive` (5 s; polaris sends PING when the node has been quiet that long) stops
polaris with an error, as for any module error. Further options: `connect_timeout` (5 s).

**Configuring the node from the configuration file.** Everything in `[module.<name>.remote]`
(and its sub-tables) is sent to the node with CONFIGURE, keeping the types: strings stay quoted,
arrays stay arrays, sub-tables become dotted keys, so the text is a valid TOML document:

```toml
[module.netdaq.remote]                  # polaris sends:
rate = 200                              #   rate = 200
label = "NaI anode"                     #   label = "NaI anode"
channels = [0, 2]                       #   channels = [0, 2]
[module.netdaq.remote.ch0]              #   ch0.threshold = 20
threshold = 20
```

`--set module.netdaq.remote.rate=500` changes it for one run like any other parameter, and
`plrsNetRecorder` stores the whole configuration, the node's part included, at the start of the
output file. The Python node passes it to `on_configure()` as a dict
(`{"rate": 200, "label": "NaI anode", "channels": [0, 2], "ch0": {"threshold": 20}}`). Instead
of the table, `remote_config_file = "node.cfg"` sends the contents of that file as they are,
for a node with its own configuration format. `ConfigParser::GetTOML(name)` returns any
parameter in this form.

**The data format** is up to you: the payload of each DATA frame is passed on unchanged as a
`plrsNetEvent` (`#include "plrsNetProtocol.h"`), with `data`, `size` and the node's event
counter `sequence`. The module receiving it gives each event back to `ev->source` when done.
Events are not lost when polaris falls behind: when all `buff_depth` buffers are in use,
polaris stops reading and TCP makes the node wait. Gaps in the node's sequence numbers are
reported at the end of the run. To check or decode the format inside polaris, derive from
`plrsModuleNetDAQ` and override `AcceptEvent()`, or write your own module after it.

`plrsNetRecorder` writes the events to a file in the same frame format (a CONFIGURE frame with
the configuration of the run, then one DATA frame per event). At the end of a run,
`plrsModuleNetDAQ` sends an end-of-run marker after the node's last event; the recorder keeps
writing until it has arrived, so the data sent during STOP is in the file too. Several
`plrsModuleNetDAQ` (several nodes) can send to one recorder.

**The node side.** The protocol (`include/plrsNetProtocol.h`) is a 16-byte header per message
and can be implemented in any language. `tools/netdaq_node.py` (installed as
`polaris-netdaq-node`) is a reference implementation in Python with no dependencies: derive
from its `Node` class and fill in `on_configure`, `on_start`, `acquire` and `on_stop` for your
hardware. Run as a program it is a simulated digitizer, to try everything on one computer:

```
cd demo3
python3 ../tools/netdaq_node.py serve --port 7000          # the node (normally on the other computer)
polaris --cfg demo3.toml --output run.dat -t 10             # in another terminal
python3 ../tools/netdaq_node.py dump run.dat               # about 2000 events, ...
```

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

