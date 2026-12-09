#ifndef PLRSNETRECORDER_H
    #define PLRSNETRECORDER_H 1

#include <fstream>
#include <map>
#include <string>

#include "plrsController.h"
#include "plrsStateMachine.h"
#include "plrsBackoff.h"
#include "plrsNetProtocol.h"

//! Writes the events received by plrsModuleNetDAQ to a binary file.
/*!
The file is a sequence of frames in the format of plrsNetProtocol.h, so it can be read with
the same code as the network stream (e.g. read_file() in tools/netdaq_node.py):

    CONFIGURE frame   the polaris configuration of the run (text), written once at the start
    DATA frames       one per event: the payload exactly as sent by the node, and its sequence
                      number in the header

Configuration ([module.<name>]):

    fcn = "plrsNetRecorder"
    output = "run.dat"       # file name; --output / --file on the commandline take precedence
    next = ""                # pass the events on to this module; default: give them back to
                             # the plrsModuleNetDAQ they came from
    eor_timeout = 60         # seconds to wait in PostRun for the end-of-run marker
                             # (longer than stop_timeout of plrsModuleNetDAQ)

Without an output file the events are only counted. Several plrsModuleNetDAQ modules may send
to the same recorder; their events are then interleaved in the file.
*/
class plrsNetRecorder : public plrsStateMachine {

public:

    plrsNetRecorder( plrsController* c );

    virtual ~plrsNetRecorder();

protected:

    void Configure();

    void Deconfigure();

    void PreRun();

    void Run();

    void PostRun();

    //! Called for every event; writes it to the file. Override to write another format.
    virtual void Write( plrsNetEvent* ev );

    //! Handles one event from the buffer. Returns false if the buffer was empty.
    bool ProcessOne();

    std::ofstream output_file;
    std::string filename;
    int next_addr;
    double eor_timeout;

    std::map<int, bool> sources;    //!< modules seen this run -> end-of-run marker received
    unsigned long long n_events;
    unsigned long long n_bytes;

    plrsBackoff idle;
};


extern "C" plrsNetRecorder* create_plrsNetRecorder( plrsController* c );

extern "C" void destroy_plrsNetRecorder( plrsNetRecorder* p );

#endif
