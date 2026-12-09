#ifndef PLRSNETPROTOCOL_H
    #define PLRSNETPROTOCOL_H 1

//! Network protocol between polaris (plrsModuleNetDAQ) and a remote DAQ node.
/*!
A remote node is a program on another computer that reads out some hardware. It listens on a
TCP port; polaris connects to it, sends commands and receives data.

Every message, in both directions, is a frame: a 16-byte header followed by `length` bytes of
payload. All integers are little-endian.

    offset  size  field
         0     4  magic     0x53524C50 ("PLRS" in memory order)
         4     2  version   protocol version, currently 1
         6     2  type      frame type, see plrsNetFrameType
         8     4  length    payload size in bytes (may be 0)
        12     4  sequence  commands: number chosen by polaris, echoed in the reply
                            data: event counter of the node (incremented by 1 per DATA frame)

Commands (polaris -> node). The node answers each with ACK or NAK carrying the same sequence
number; the payload of ACK/NAK is a text message (may be empty), e.g. the reason of a NAK.

    HELLO      payload: text "polaris <version>". Sent right after connecting.
               ACK payload: identification of the node (shown in the log).
    CONFIGURE  payload: the [module.<name>.remote] table of the configuration file as a TOML
               document, one "key = value" per line with the values typed as in the file
               (strings quoted, arrays on one line, no comments) and sub-tables as dotted keys:
                   label = "NaI anode"
                   channels = [0, 2]
                   ch0.threshold = 20
               With remote_config_file, the contents of that file instead.
    START      payload: text "run_start = <unix time>". Start acquiring and sending DATA.
    STOP       stop acquiring. The node must send all remaining DATA frames *before* the ACK:
               polaris keeps reading data until the ACK, so nothing is lost.
    PAUSE      stop sending data until RESUME (a node may NAK it: polaris only warns).
    RESUME
    PING       keep-alive; the node answers ACK.
    USER       payload: text typed by the user as /<module>/<text> during a run.
    BYE        polaris is about to close the connection (no reply needed).

Node -> polaris, without request:

    DATA       payload: one event in the format agreed between the node and the modules that
               process it in polaris (polaris does not interpret it).
    LOG        payload: text; printed in the polaris log.

Commands and their replies are matched by sequence number, so DATA and LOG frames may be sent
at any time, also between a command and its reply.
*/

#include <cstdint>
#include <cstring>

namespace plrsNet{

const uint32_t MAGIC   = 0x53524C50;    //!< "PLRS" when stored little-endian
const uint16_t VERSION = 1;
const unsigned HEADER_SIZE = 16;

enum FrameType : uint16_t {
    // commands, polaris -> node
    HELLO     = 1,
    CONFIGURE = 2,
    START     = 3,
    STOP      = 4,
    PAUSE     = 5,
    RESUME    = 6,
    PING      = 7,
    USER      = 8,
    BYE       = 9,
    // replies and data, node -> polaris
    ACK       = 0x81,
    NAK       = 0x82,
    DATA      = 0x90,
    LOG       = 0x91
};

inline const char* TypeName( uint16_t t ){
    switch( t ){
        case HELLO: return "HELLO";         case CONFIGURE: return "CONFIGURE";
        case START: return "START";         case STOP: return "STOP";
        case PAUSE: return "PAUSE";         case RESUME: return "RESUME";
        case PING: return "PING";           case USER: return "USER";
        case BYE: return "BYE";             case ACK: return "ACK";
        case NAK: return "NAK";             case DATA: return "DATA";
        case LOG: return "LOG";
        default: return "unknown";
    }
}

struct Header{
    uint32_t magic    = MAGIC;
    uint16_t version  = VERSION;
    uint16_t type     = 0;
    uint32_t length   = 0;
    uint32_t sequence = 0;
};

inline void Put16( unsigned char* p, uint16_t v ){ p[0] = v & 0xff; p[1] = v >> 8; }
inline void Put32( unsigned char* p, uint32_t v ){ for( int i=0; i<4; ++i ) p[i] = ( v >> (8*i) ) & 0xff; }
inline uint16_t Get16( const unsigned char* p ){ return uint16_t( p[0] | ( p[1] << 8 ) ); }
inline uint32_t Get32( const unsigned char* p ){
    return uint32_t( p[0] ) | ( uint32_t( p[1] ) << 8 ) | ( uint32_t( p[2] ) << 16 ) | ( uint32_t( p[3] ) << 24 );
}

//! Writes the header into 16 bytes at buf.
inline void Encode( const Header& h, unsigned char* buf ){
    Put32( buf, h.magic );
    Put16( buf+4, h.version );
    Put16( buf+6, h.type );
    Put32( buf+8, h.length );
    Put32( buf+12, h.sequence );
}

//! Reads a header from 16 bytes at buf. Returns false if the magic number is wrong.
inline bool Decode( const unsigned char* buf, Header& h ){
    h.magic = Get32( buf );
    h.version = Get16( buf+4 );
    h.type = Get16( buf+6 );
    h.length = Get32( buf+8 );
    h.sequence = Get32( buf+12 );
    return h.magic==MAGIC;
}

}   // namespace plrsNet


//! One event received from a remote node, as passed between polaris modules.
/*!
plrsModuleNetDAQ allocates a pool of these and gives them to the next module; the last module
of the chain must give each one back to the module that sent it:

    plrsNetEvent* ev = reinterpret_cast<plrsNetEvent*>( PullFromBuffer() );
    if( ev ){
        if( !( ev->flags & plrsNetEvent::END_OF_RUN ) )
            Process( ev->data, ev->size );
        PushToBuffer( ev->source, ev );     // back to the plrsModuleNetDAQ it came from
    }

At the end of a run, after the node has acknowledged STOP (and so has sent all its data),
plrsModuleNetDAQ sends one event with flags = END_OF_RUN and no data down the chain. A module
that must see every event, such as a recorder, keeps processing in PostRun() until that
marker has arrived (see plrsNetRecorder). Pass it on like any other event.
*/
struct plrsNetEvent{
    enum { END_OF_RUN = 1 };
    uint32_t flags;     //!< END_OF_RUN for the end-of-run marker, otherwise 0
    uint32_t sequence;  //!< sequence number of the DATA frame (event counter of the node)
    uint32_t size;      //!< bytes of data
    uint32_t capacity;  //!< bytes allocated for data (max_event_size)
    int      source;    //!< module ID of the plrsModuleNetDAQ that received it
    uint64_t time_ms;   //!< plrsController::GetMSTimeStamp() when it was received
    char*    data;      //!< payload of the DATA frame
};

#endif
