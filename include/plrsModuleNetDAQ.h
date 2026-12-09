#ifndef PLRSMODULENETDAQ_H
    #define PLRSMODULENETDAQ_H 1

#include <string>
#include <vector>
#include <chrono>
#include <sstream>

#include "plrsController.h"
#include "plrsStateMachine.h"
#include "plrsBackoff.h"
#include "plrsNetProtocol.h"

//! DAQ module that takes data from a remote node over the network (TCP).
/*!
The node runs on another computer, reads out its hardware and talks to polaris with the
protocol described in plrsNetProtocol.h. This module

    Configure()    connects to the node, sends HELLO and CONFIGURE, allocates the event buffers
    PreRun()       sends START
    Run()          receives DATA frames into the buffers and passes them to the next module
    Pause/Resume   send PAUSE / RESUME
    PostRun()      sends STOP and keeps receiving data until the node acknowledges it
    Deconfigure()  sends BYE, closes the connection and frees the buffers

If the connection breaks or the node refuses a command (NAK), the module reports ERROR and
polaris stops cleanly. Events are passed on as plrsNetEvent*; when all buffers are in use
downstream the module stops reading, so TCP flow control slows the node down instead of
losing data.

Configuration ([module.<name>]):

    fcn = "plrsModuleNetDAQ"     # built into libpolaris, no lib needed
    host = "192.168.1.20"        # node address (required)
    port = 7000                  # node port (required)
    next = "recorder"            # module receiving the events
    buff_depth = 100             # number of event buffers
    max_event_size = 1048576     # bytes; a larger DATA frame is an error
    connect_timeout = 5          # seconds
    reply_timeout = 10           # seconds to wait for ACK of a command (STOP: stop_timeout)
    stop_timeout = 30
    keepalive = 5                # seconds without any frame before sending PING (0: never)
    remote_config_file = ""      # if given, its contents are sent with CONFIGURE ...
    [module.<name>.remote]       # ... otherwise this table, as TOML (see plrsNetProtocol.h)
    sampling_rate = 1000

Commands typed as /<name>/<text> during a run are sent to the node as USER frames and its
reply is printed.
*/
class plrsModuleNetDAQ : public plrsStateMachine {

public:

    plrsModuleNetDAQ( plrsController* c );

    virtual ~plrsModuleNetDAQ();

protected:

    void Configure();

    void Deconfigure();

    void PreRun();

    void Run();

    void PostRun();

    void Pause();

    void Resume();

    void Idle();

    void CommandHandler();

    //! Called for every DATA frame before it is passed on; return false to drop the event.
    //! Override in a derived class to check or decode the agreed data format.
    virtual bool AcceptEvent( plrsNetEvent* ){ return true; }

    //! Text sent with CONFIGURE. Default: remote_config_file or the [module.<name>.remote] table.
    virtual std::string RemoteConfig();

    //! Appends the parameters of directory dir (and its sub-directories) as TOML lines.
    void AppendTOML( const std::string& dir, const std::string& key_prefix, std::stringstream& ss );

    static std::string QuoteKey( const std::string& k );    //!< bare TOML key, or quoted if needed

    // ---- connection --------------------------------------------------------------------

    bool Connect();
    void Disconnect();

    bool SendFrame( uint16_t type, const std::string& payload, uint32_t seq );

    //! Sends a command and waits up to timeout seconds for its ACK, handling the DATA and LOG
    //! frames that arrive meanwhile. Returns true on ACK; reply is the text of the ACK/NAK.
    //! On NAK, time-out or a broken connection it returns false and sets error.
    bool Transact( uint16_t type, const std::string& payload, double timeout, std::string* reply = 0 );

    //! Waits up to timeout_ms for a frame and handles it. Returns 1 if a frame was handled,
    //! 0 if none arrived, -1 on error (connection lost, protocol error).
    int ReceiveOne( int timeout_ms );

    bool ReadExact( void* buf, size_t n );

    void HandleData( const plrsNet::Header& h );

    plrsNetEvent* TakeFree();       //!< a free event buffer from our FIFO, or 0

    void CheckKeepAlive();

    void Fail( const std::string& msg );   //!< prints msg, reports ERROR

    std::string host;
    int port;
    int fd;

    int next_addr;
    unsigned int buff_depth;
    unsigned int max_event_size;
    double connect_timeout;
    double reply_timeout;
    double stop_timeout;
    double keepalive;

    std::vector<plrsNetEvent*> events;  //!< every buffer allocated, to free them in Deconfigure
    plrsNetEvent* spare;                //!< free buffer for the next DATA frame
    plrsNetEvent* eor;                  //!< end-of-run marker, kept out of the pool
    std::vector<char> scratch;          //!< payload of non-DATA frames

    uint32_t cmd_seq;           //!< sequence number of the last command sent
    bool     waiting;           //!< inside Transact
    uint32_t waiting_seq;
    int      reply_type;        //!< ACK/NAK received for waiting_seq, 0 if none yet
    std::string reply_text;
    std::string error;

    std::chrono::steady_clock::time_point last_rx;  //!< last frame received
    std::chrono::steady_clock::time_point ping_sent;
    bool ping_pending;
    uint32_t ping_seq;

    // statistics of the run
    uint64_t n_events;
    uint64_t n_bytes;
    uint64_t n_dropped;     //!< rejected by AcceptEvent, or no buffer after STOP
    uint64_t n_gaps;        //!< events missing according to the sequence numbers
    bool     have_seq;
    uint32_t last_seq;
    bool     stopping;      //!< in PostRun: data without free buffer is dropped, not waited for

    plrsBackoff idle;
};


extern "C" plrsModuleNetDAQ* create_plrsModuleNetDAQ( plrsController* c );

extern "C" void destroy_plrsModuleNetDAQ( plrsModuleNetDAQ* p );


#endif
