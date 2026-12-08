# polaris

*polaris* is a general-purpose, modular and versatile framework for facilitating small- to mid-scale data acquisition. In the *polaris* framework:

* User-specific functionalities are implemented as runtime dynamic loaded libraries (DLL) referred to as modules.
* Each module is launched as a separate thread for fast and efficient multi-tasking.
* *polaris* framework acts as a common platform that coordinates the transition of user modules throughout different phases of DAQ, and the communication between them.

NOTE: if this program is used in your experiment, please cite the following work: *Suerfu, B., 2018. Polaris: a general-purpose, modular data acquisition framework. Journal of Instrumentation, 13(12), p.T12004.*

### Requirement

*polaris* is based on Linux OS and Linux API. Library dependence is minimal: in addition to standard C++ libraries, it requires pthread and dll at the least.

If inter-process/inter-host communication is needed, the default interface module is linux socket. However user can easily implement an interface module that utilizes other socket libraries.

Real-time graphics (demo2) are done in Python: polaris streams data through its socket interface module (plrsModuleInterface) to `demo2/live_plot.py`, which plots it with matplotlib. This needs Python 3.11+ (or `pip install tomli` for older versions) and matplotlib; ROOT is no longer required.


## Getting Started

### Obtaining the source code

To get a copy of *polaris*, open terminal and run:

    git clone https://github.com/suerfu/polaris


### Compiling

Requirements: a C++11 compiler and CMake 3.14 or newer. The TOML parser (toml11) is used if it is installed, otherwise CMake downloads it automatically.

From the *polaris* directory:

    cmake -S . -B build
    cmake --build build -j

(`mkdir build; cd build; cmake ..; make` works as well.) The default build type is Release; add `-DCMAKE_BUILD_TYPE=Debug` for a debug build. To run the unit tests:

    ctest --test-dir build

### Installing

    sudo cmake --install build          # or: cd build; sudo make install

This installs into /usr/local:

    /usr/local/bin/polaris                 main program
    /usr/local/bin/polaris-cfg2toml        converter for old .cfg configuration files
    /usr/local/lib/libpolaris.so*          polaris library
    /usr/local/include/polaris/            headers for writing modules
    /usr/local/lib/cmake/polaris/          CMake package files

`polaris` can be run right away: it finds libpolaris relative to its own location, so no `LD_LIBRARY_PATH` is needed (when installing as root, `ldconfig` is also run so that module libraries linked with `-lpolaris` find it).

To install somewhere else, e.g. without root access:

    cmake --install build --prefix $HOME/.local

To uninstall what was installed from a build directory:

    sudo cmake --build build --target uninstall

Notes:
  * `ldconfig` is run only when installing as root into the real filesystem. Disable it with `-DPOLARIS_RUN_LDCONFIG=OFF`; it is skipped automatically for staged installs (`DESTDIR=/tmp/stage cmake --install build`), e.g. when packaging.
  * The whole sequence in one line: `cmake -S . -B build && cmake --build build -j && sudo cmake --install build`.

#### Upgrading from an older installation

Installing over an older polaris (version 1.1.3 or earlier, installed before the TOML configuration format) overwrites its files, but one file from the old CMake package is left behind. It is harmless, but can be removed:

    sudo rm -f /usr/local/lib/cmake/polaris/polarisTargets-noconfig.cmake

Old configuration files must be converted to TOML with `polaris-cfg2toml` (see *Converting old .cfg files* below), and modules built against the old headers should be recompiled.

#### Using polaris from another CMake project

Modules can be built with CMake against an installed polaris:

```cmake
find_package(polaris 1.1 REQUIRED)
add_library(mymodule SHARED src/MyModule.cpp)
target_link_libraries(mymodule PRIVATE polaris::polaris)
```

For a non-standard install location pass `-DCMAKE_PREFIX_PATH=/path/to/prefix`.


### Running polaris

The syntax for running *polaris* main program is:

    polaris --cfg config-file.toml --foo bar0 bar1

where config-file.toml (a [TOML](https://toml.io) file) contains information about
1. where to find the libraries containing user modules, and
2. custom parameters passed to the user modules.

Modules should be created by inheriting from plrs StateMachine such that all modules consistently and coherently follow a number of global rules.

Additional arbitrary arguments can be passed along through the commandline interface. In the above case, the additional argument is equivalent to the following lines in the config file

    [cmdl]
    foo = ["bar0", "bar1"]

and is accessed as /cmdl/foo. These values (bar0, bar1) are stored as an array of strings and transformed depending on the type of the data by different Get methods. For details, please refer to later section on ConfigParser.

#### Overriding the configuration file from the commandline

Any parameter of the configuration file can be changed for one run with `--set KEY=VALUE`
(short form `-s`), without editing the file:

    polaris --cfg daq.toml --set module.daq.sample_interval=5000 module.recorder.enable=false
    polaris --cfg daq.toml -s /module/daq/board0/address=0xEE000000 -s 'module.daq."board*".enable=true'

* KEY is a TOML dotted key (`module.daq.board0.address`) or a path (`/module/daq/board0/address`).
  Quote key parts that are not plain words, as in TOML: `module.daq."board*".enable`.
* VALUE is read as a TOML value, so it keeps its type: `5000`, `0xEE000000`, `1.5`, `true`,
  `"text"`, `[1, 2, 3]`. Text that is not valid TOML is taken as a string, so `label=NaI-anode`
  needs no TOML quotes. A value with spaces must be one shell word: `--set 'label=NaI anode'`.
* An inline table such as `--set 'module.daq.board1={enable = true, address = 0xEF000000}'`
  creates a table, or adds/replaces those keys in an existing one.
* Overrides are applied after all configuration files (and their includes), in commandline
  order, and replace the value of the file.
* One `--set` takes every `KEY=VALUE` that follows it, up to the next option starting with
  `-`, so it is not needed in front of each override (repeating it works too):

      polaris --cfg daq.toml --set module.daq.sample_interval=5000 module.recorder.enable=false /module/daq/board0/address=0xEE000000 -t 60

  Here all three are overrides and `-t 60` is a separate option. Every word after `--set` is
  taken as an override, and a word without `=` is an error, so place other arguments elsewhere.
* Setting a parameter that is not in the configuration file prints a warning, since it is
  usually a misspelled name. Replacing a table by a plain value, or using a parameter as a
  table, is an error and polaris does not start.
* The overrides are appended as comments to the configuration text returned by
  `ConfigParser::GetConfigFileTxt()`, so that output files that store the configuration also
  record them. They are kept under `/cmdl/set` as well.

Modules can apply overrides themselves with `ConfigParser::Override("KEY=VALUE")`.

#### Time allowed for state changes

When the state changes (initialize, configure, start/stop a run, ...), the controller waits
until every module has reached the new state. If a module takes longer than the state
time-out, polaris reports `Time out error: not all modules reached state ...` and stops.
The default is 30 seconds. Modules that need longer, e.g. to configure many hardware boards,
can be given more time at the top level of the configuration file (before any `[table]`):

    state_timeout = 120     # seconds

or on the commandline, which takes precedence over the file:

    polaris --cfg daq.toml --state-timeout 120

#### Stopping polaris

A run ends when the time given with `-t` has passed, when `quit` (or `q`) is typed in the
terminal, or with Ctrl+C. With `--no-input` (no keyboard commands, e.g. for unattended runs)
only `-t` and Ctrl+C remain.

polaris exits with status 0 when the run ended normally (including `-t`, `quit` and
Ctrl+C) and 1 when it stopped because of an error, so scripts can check `$?`.

`-t` is live time: time spent paused (`pause` / `resume`) is not counted. It is measured
with a monotonic clock, so changes of the system clock (NTP, suspend/resume) do not shorten
or lengthen the run. Modules can read it with `ctrl->GetLiveTime()` (seconds);
`ctrl->GetTimeStamp()` remains the wall-clock time for dating events and files.

Ctrl+C does not kill polaris: like `quit`, it stops the run, lets every module finish
(PostRun, Deconfigure, ...) and closes the output files, then polaris exits normally. The same
happens for `kill <pid>` (SIGTERM) and when the terminal is closed (SIGHUP). If the stop
itself hangs, a second Ctrl+C ends the program immediately, without cleanup.

Modules do not need to do anything for this. The signals are received by a dedicated thread,
so system calls in module threads are never interrupted (no `EINTR`) by Ctrl+C. Modules
should not install their own handlers for these signals.

## Creating Custom Module

Every custom module must inherit from plrsStateMachine object to make sure everything is coherent and consistent in terms of 
1. state transition and
2. inter-module communication.

### State transition
*polaris* uses finite-state-machine (FSM) architecture: the state of the system must be one of (NULL, INIT, CONFIG, RUN, END, ERROR). Users specify what the module should be doing at each transition and in each state by implementing certain functions. For example, the function 
```c++
void Configure()
```

is invoked when the state transitions from INIT to CONFIG. And likewise the functions
```c++
void PreRun()
void Run()
void PostRun()
````
are invoded in order when the state goes into the RUN state and then back to CONFIG state when the run is finished.

The FSM architecture ensures that multiple different modules have well-defined behaviors at each stages of the program execution. For example, by implementing COnfigure() method, a run is never started without first configuring the device.

#### State vs Status

*polaris* distinguishes *State* from *Status*: although both have exact set of values (*NULL, INIT, CONFIG, RUN, END, ERROR*), *State* is a global property that indicates **which state *polaris* want you to go to** while *Status* is a local property that indicates **which state user module is currently in**. *State* is obtained by each module by 
```c++
DAQSTATE GetState()
```
However, since *State* is a global property, it cannot be set by user modules. On the other hand, user modules report its *Status* to *polaris* by using
```c++
void SetStatus( DAQSTATE state)
```
If user module sets a wrong (inconsistent) status, reports error status, or didn't manage go to the target status in time, the global state goes to *ERROR* and the program tries to terminate safely.

Therefore, when implementing certain functions, it is necessary to report that local state transition is successful, or check that global state is still consistent with local status. For example, at the end of Configure() function, one should call SetStatus(CONFIG) to report that configuration was successful:
```c++
void Configure(){
    // configure your device
    SetStatus( CONFIG );
}
```
Similarly, in the Run() method, one should make sure that global *State* is still *RUN* between successive events:
```c++
void Run(){
    while( GetState()==RUN ){
        // Acquire your data and process events
    }
}
```

#### Inter-module Communication

Frequently during data acquisition, different modules need to communicate to each other or pass data along. One example is once data is acquired by DAQ module, data should be passed on to recorder objects to write to disk, then optionally data can be passed to graphics object for visualization. For fast DAQ, copying large amount of data is not efficient, therefore one should be using pointers to data buffer instead.

When each user module is created, *polaris* framework allocates a FIFO circular buffer for every module which is used to store pointers to data. The FIFO buffer is not fixed inside: when new pointers are pushed in when the buffer is full, then it simply grows in size without losing current pointers.

Buffers are accessed by each module using
```c++
void* PullFromBuffer()
```
Above function pulls a general pointer from its own FIFO buffer. If the buffer is emply, it returns a pointer of value 0. Since the framework does not know what data type user is using, the pointer is of type void and user has to cast it to his/her own data type.

Once done with using the resources pointer by the pointer, the pointer should be passed on to the next module in line. This is done by
```c++
void PushToBuffer( int ID, void* ptr)
```
This will give the pointer to the module with the specified ID. The ID of each module can be looked up by using
```c++
void GetIDByName( string module_name)
```
To do this, the name of the module one is trying to pass data to should be specified. Usually this is done in the configuration file. Two special IDs are already provided, and they are access ed by
```c++
int GetNextID()
int GetPrevID()
```
These two IDs corresponds to the modules specified in config file with the key word next_module and prev_module, respectively. In this case, a config file will look like the following:
```toml
[module.module1]
next_module = "xxx"
prev_module = "yyy"

[module.module2]
next_module = "xxx"
prev_module = "yyy"
```

#### Writing Configuration Files

Polaris obtains many essential informations via configuration files users specify. Configuration files use the [TOML](https://toml.io) format and should follow the following structure:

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

#### Converting old .cfg files

Configuration files in the old polaris format (`key : value,` and `dir { ... }`) can be converted with

    polaris-cfg2toml old.cfg              # writes old.toml (tools/cfg2toml.py in the source tree)
    polaris-cfg2toml *.cfg --recursive    # also converts files pulled in with $include

Values are typed (integers, floats, booleans, strings, arrays), comments are kept, and the result is checked by parsing it back. Problems the old parser silently accepted, such as a missing comma between two parameters, are reported as warnings.

### Example

The example modules of demo1 (`demo1/lib/librandom.so`, also used by demo0 and demo2) are
built together with polaris by `cmake --build build` (disable with
`-DPOLARIS_BUILD_EXAMPLES=OFF`), and `ctest --test-dir build` runs demo0 and demo1 for two
seconds each. demo1 can also be built on its own against an installed polaris, which is the
template for building your own modules:

    cmake -S demo1 -B demo1/build        # add -DCMAKE_PREFIX_PATH=<prefix> for a non-standard install
    cmake --build demo1/build

The configuration files load the library relative to the demo directory, so run polaris from there:

    cd demo1
    polaris --cfg demo1.toml --output foo.txt

which reads random numbers from /dev/random and increment/decrement previous data depending on the eveness/oddness of the random number, therefore simulating 'random walk'.

The program can be stopped at any time by typing:

    quit ( or simply q)

in the terminal, or with Ctrl+C (see [Stopping polaris](#stopping-polaris)).

## Authors

* **Suerfu** - *Initial work* - https://github.com/suerfu

## License

This project is licensed under the MIT License - see the [LICENSE.md](LICENSE.md) file for details

