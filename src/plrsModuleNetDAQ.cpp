#include "plrsModuleNetDAQ.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <unistd.h>

using namespace plrsNet;
using std::string;
typedef std::chrono::steady_clock Clock;


extern "C" plrsModuleNetDAQ* create_plrsModuleNetDAQ( plrsController* c ){ return new plrsModuleNetDAQ(c); }

extern "C" void destroy_plrsModuleNetDAQ( plrsModuleNetDAQ* p ){ delete p; }


namespace {

double Seconds( Clock::duration d ){
    return std::chrono::duration<double>( d ).count();
}

string Trim( const string& s ){
    size_t a = s.find_first_not_of( " \t\r\n" );
    if( a==string::npos )
        return "";
    size_t b = s.find_last_not_of( " \t\r\n" );
    return s.substr( a, b-a+1 );
}

}


plrsModuleNetDAQ::plrsModuleNetDAQ( plrsController* c ) : plrsStateMachine( c ){
    port = -1;
    fd = -1;
    next_addr = -1;
    buff_depth = 100;
    max_event_size = 1<<20;
    connect_timeout = 5;
    reply_timeout = 10;
    stop_timeout = 30;
    keepalive = 5;
    spare = 0;
    eor = 0;
    cmd_seq = 0;
    waiting = false;
    waiting_seq = 0;
    reply_type = 0;
    ping_pending = false;
    ping_seq = 0;
    n_events = n_bytes = n_dropped = n_gaps = 0;
    have_seq = false;
    last_seq = 0;
    stopping = false;
}


plrsModuleNetDAQ::~plrsModuleNetDAQ(){
    Disconnect();
    for( size_t i=0; i<events.size(); ++i ){
        delete[] events[i]->data;
        delete events[i];
    }
}


void plrsModuleNetDAQ::Fail( const string& msg ){
    error = msg;
    Print( "Error: "+msg+"\n", ERR );
    SetStatus( ERROR );
    Disconnect();   // nothing more can be received; PostRun and Deconfigure see fd<0
}


// =========================================================================================
// State transitions
// =========================================================================================

void plrsModuleNetDAQ::Configure(){

    ConfigParser* cp = GetConfigParser();
    string path = "/module/"+GetModuleName()+"/";

    host = cp->GetString( path+"host", cp->GetString( path+"hostname", "" ) );
    port = cp->GetInt( path+"port", -1 );
    buff_depth = cp->GetInt( path+"buff_depth", buff_depth );
    max_event_size = cp->GetInt( path+"max_event_size", max_event_size );
    connect_timeout = cp->GetDouble( path+"connect_timeout", connect_timeout );
    reply_timeout = cp->GetDouble( path+"reply_timeout", reply_timeout );
    stop_timeout = cp->GetDouble( path+"stop_timeout", stop_timeout );
    keepalive = cp->GetDouble( path+"keepalive", keepalive );

    if( host=="" || port<=0 || port>65535 ){
        Fail( "set host and port (1-65535) of the remote node in [module."+GetModuleName()+"]" );
        return;
    }
    if( buff_depth==0 || max_event_size==0 ){
        Fail( "buff_depth and max_event_size must be positive" );
        return;
    }

    string next = cp->GetString( path+"next", cp->GetString( path+"next_module", "" ) );
    next_addr = next=="" ? -1 : ctrl->GetIDByName( next );
    if( next_addr<0 ){
        Print( "Warning: no valid next module ('"+next+"'); events are received and discarded\n", ERR );
        next_addr = GetID();
    }

    if( !Connect() )
        return;

    string reply;
    if( !Transact( HELLO, "polaris "+ctrl->GetVersion(), reply_timeout, &reply ) ){
        Fail( error );
        return;
    }
    Print( "connected to "+host+":"+std::to_string( port )+( reply.empty() ? "" : " ("+reply+")" )+"\n", INFO );

    string config = RemoteConfig();
    if( GetStatus()==ERROR )
        return;
    if( !Transact( CONFIGURE, config, reply_timeout, &reply ) ){
        Fail( error );
        return;
    }
    if( !reply.empty() )
        Print( "node configured: "+reply+"\n", INFO );

    for( unsigned int i=0; i<=buff_depth; ++i ){
        plrsNetEvent* ev = new plrsNetEvent();
        ev->flags = 0;
        ev->data = new char[max_event_size];
        ev->capacity = max_event_size;
        ev->size = 0;
        ev->sequence = 0;
        ev->source = GetID();
        ev->time_ms = 0;
        events.push_back( ev );
        if( i<buff_depth )
            PushToBuffer( GetID(), ev );
        else
            eor = ev;       // the extra one is the end-of-run marker
    }
}


void plrsModuleNetDAQ::Deconfigure(){
    if( fd>=0 )
        SendFrame( BYE, "", ++cmd_seq );
    Disconnect();

    // Forget the pointers waiting in our buffer, then free every event allocated.
    while( PullFromBuffer()!=0 ){}
    spare = 0;
    eor = 0;
    for( size_t i=0; i<events.size(); ++i ){
        delete[] events[i]->data;
        delete events[i];
    }
    events.clear();
}


void plrsModuleNetDAQ::PreRun(){
    n_events = n_bytes = n_dropped = n_gaps = 0;
    have_seq = false;
    stopping = false;
    ping_pending = false;
    last_rx = Clock::now();
    idle.Reset();

    if( fd<0 ){
        Fail( "not connected to the remote node" );
        return;
    }
    string reply;
    if( !Transact( START, "run_start = "+std::to_string( ctrl->GetTimeStamp() ), reply_timeout, &reply ) ){
        Fail( error );
        return;
    }
    Print( "run started on the node"+( reply.empty() ? string("") : ": "+reply )+"\n", INFO );
}


void plrsModuleNetDAQ::Run(){

    if( fd<0 ){         // failed; wait for polaris to stop
        idle.Wait();
        return;
    }

    // Read a frame only when there is a buffer for it: if the modules downstream are slow,
    // the data stays in the socket and TCP makes the node wait.
    if( spare==0 )
        spare = TakeFree();
    if( spare==0 ){
        last_rx = Clock::now();     // not the node's fault: do not ping meanwhile
        idle.Wait();
        return;
    }
    idle.Reset();

    if( ReceiveOne( 10 )==0 )
        CheckKeepAlive();
}


void plrsModuleNetDAQ::PostRun(){

    stopping = true;
    if( fd>=0 ){
        string reply;
        if( Transact( STOP, "", stop_timeout, &reply ) )
            Print( "run stopped on the node"+( reply.empty() ? string("") : ": "+reply )+"\n", INFO );
        else
            Fail( error );
    }

    // Tell the modules downstream that every event of the run has been sent.
    if( eor && next_addr!=GetID() ){
        eor->flags = plrsNetEvent::END_OF_RUN;
        eor->size = 0;
        eor->sequence = last_seq;
        eor->time_ms = ctrl->GetMSTimeStamp();
        PushToBuffer( next_addr, eor );
    }

    std::stringstream ss;
    ss << "received " << n_events << " events, " << n_bytes << " bytes";
    if( n_gaps )
        ss << ", " << n_gaps << " missing according to the sequence numbers";
    if( n_dropped )
        ss << ", " << n_dropped << " dropped";
    Print( ss.str()+"\n", INFO );

    if( spare ){
        PushToBuffer( GetID(), spare );
        spare = 0;
    }
}


void plrsModuleNetDAQ::Pause(){
    if( fd<0 )
        return;
    string reply;
    if( !Transact( PAUSE, "", reply_timeout, &reply ) ){
        if( fd<0 )
            Fail( error );
        else
            Print( "Warning: "+error+"; the node keeps sending data while paused\n", ERR );
    }
}


void plrsModuleNetDAQ::Resume(){
    if( fd<0 )
        return;
    string reply;
    if( !Transact( RESUME, "", reply_timeout, &reply ) ){
        if( fd<0 )
            Fail( error );
        else
            Print( "Warning: "+error+"\n", ERR );
    }
    last_rx = Clock::now();
}


void plrsModuleNetDAQ::Idle(){
    Run();      // keep receiving: a node that cannot pause still sends data
}


void plrsModuleNetDAQ::CommandHandler(){
    plrsCommand c = PullCommand();
    string text = Trim( c.cmd );
    if( text.empty() || fd<0 )
        return;
    string reply;
    if( Transact( USER, text, reply_timeout, &reply ) )
        Print( "node: "+( reply.empty() ? string("OK") : reply )+"\n", INFO );
    else if( fd<0 )
        Fail( error );
    else
        Print( error+"\n", ERR );
}


string plrsModuleNetDAQ::RemoteConfig(){

    ConfigParser* cp = GetConfigParser();
    string path = "/module/"+GetModuleName()+"/";

    string file = cp->GetString( path+"remote_config_file", "" );
    if( file!="" ){
        std::ifstream in( file );
        if( !in ){
            Fail( "cannot read remote_config_file "+file );
            return "";
        }
        std::stringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    // [module.<name>.remote] and its sub-tables as "key = value" lines, each a valid TOML
    // line (so the whole text is a TOML document); sub-tables become dotted keys:
    //   [module.daq.remote.ch0] threshold = 10   ->   ch0.threshold = 10
    std::stringstream ss;
    AppendTOML( path+"remote/", "", ss );
    return ss.str();
}


void plrsModuleNetDAQ::AppendTOML( const string& dir, const string& key_prefix, std::stringstream& ss ){
    ConfigParser* cp = GetConfigParser();
    std::map< string, std::vector<string> > entries = cp->GetListOfParameters( dir );
    std::vector<string> subdirs;
    for( auto& e : entries ){
        string name = e.first.substr( dir.size() );
        if( !name.empty() && name.back()=='/' ){        // a sub-table: after the plain keys
            subdirs.push_back( name.substr( 0, name.size()-1 ) );
            continue;
        }
        ss << key_prefix << QuoteKey( name ) << " = " << cp->GetTOML( e.first ) << '\n';
    }
    for( auto& sub : subdirs )
        AppendTOML( dir+sub+"/", key_prefix+QuoteKey( sub )+".", ss );
}


string plrsModuleNetDAQ::QuoteKey( const string& k ){
    bool bare = !k.empty();
    for( char c : k )
        bare = bare && ( isalnum( (unsigned char) c ) || c=='_' || c=='-' );
    if( bare )
        return k;
    string q = "\"";
    for( char c : k ){
        if( c=='"' || c=='\\' )
            q += '\\';
        q += c;
    }
    return q+"\"";
}


// =========================================================================================
// Network
// =========================================================================================

bool plrsModuleNetDAQ::Connect(){

    struct addrinfo hints, *res = 0;
    memset( &hints, 0, sizeof(hints) );
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int rc = getaddrinfo( host.c_str(), std::to_string( port ).c_str(), &hints, &res );
    if( rc!=0 ){
        Fail( "cannot resolve "+host+": "+gai_strerror( rc ) );
        return false;
    }

    string why = "no address";
    for( struct addrinfo* a = res; a!=0; a = a->ai_next ){
        int s = socket( a->ai_family, a->ai_socktype, a->ai_protocol );
        if( s<0 ){
            why = strerror( errno );
            continue;
        }
        // non-blocking connect, so that an unreachable host fails after connect_timeout
        fcntl( s, F_SETFL, fcntl( s, F_GETFL ) | O_NONBLOCK );
        rc = connect( s, a->ai_addr, a->ai_addrlen );
        if( rc<0 && errno==EINPROGRESS ){
            Clock::time_point deadline = Clock::now() + std::chrono::milliseconds( int( connect_timeout*1000 ) );
            rc = -1;
            errno = ETIMEDOUT;
            while( Clock::now()<deadline ){
                struct pollfd p = { s, POLLOUT, 0 };
                int n = poll( &p, 1, 200 );
                ctrl->UpdateWDTimer( 2 );
                if( n>0 ){
                    int err = 0;
                    socklen_t len = sizeof(err);
                    getsockopt( s, SOL_SOCKET, SO_ERROR, &err, &len );
                    rc = err ? -1 : 0;
                    errno = err;
                    break;
                }
                if( n<0 && errno!=EINTR )
                    break;
            }
        }
        if( rc==0 ){
            fcntl( s, F_SETFL, fcntl( s, F_GETFL ) & ~O_NONBLOCK );
            int one = 1;
            setsockopt( s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one) );
            setsockopt( s, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one) );
            // a frame that has started must arrive completely within this time
            struct timeval tv = { 10, 0 };
            setsockopt( s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv) );
            setsockopt( s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv) );
            fd = s;
            break;
        }
        why = strerror( errno );
        close( s );
    }
    freeaddrinfo( res );

    if( fd<0 ){
        Fail( "cannot connect to "+host+":"+std::to_string( port )+": "+why );
        return false;
    }
    last_rx = Clock::now();
    return true;
}


void plrsModuleNetDAQ::Disconnect(){
    if( fd>=0 ){
        close( fd );
        fd = -1;
    }
}


bool plrsModuleNetDAQ::SendFrame( uint16_t type, const string& payload, uint32_t seq ){
    if( fd<0 )
        return false;
    Header h;
    h.type = type;
    h.length = payload.size();
    h.sequence = seq;
    unsigned char head[HEADER_SIZE];
    Encode( h, head );

    struct iovec iov[2] = { { head, HEADER_SIZE }, { const_cast<char*>( payload.data() ), payload.size() } };
    struct msghdr msg;
    memset( &msg, 0, sizeof(msg) );
    msg.msg_iov = iov;
    msg.msg_iovlen = payload.empty() ? 1 : 2;
    size_t total = HEADER_SIZE + payload.size();
    size_t sent = 0;
    while( sent<total ){
        ssize_t n = sendmsg( fd, &msg, MSG_NOSIGNAL );
        if( n<0 ){
            if( errno==EINTR )
                continue;
            error = string( "cannot send " )+TypeName( type )+" to the node: "+strerror( errno );
            Disconnect();
            return false;
        }
        sent += n;
        // skip what was sent
        while( n>0 && msg.msg_iovlen>0 ){
            size_t take = std::min( size_t( n ), msg.msg_iov[0].iov_len );
            msg.msg_iov[0].iov_base = static_cast<char*>( msg.msg_iov[0].iov_base ) + take;
            msg.msg_iov[0].iov_len -= take;
            n -= take;
            if( msg.msg_iov[0].iov_len==0 ){
                ++msg.msg_iov;
                --msg.msg_iovlen;
            }
        }
    }
    return true;
}


bool plrsModuleNetDAQ::ReadExact( void* buf, size_t n ){
    char* p = static_cast<char*>( buf );
    while( n>0 ){
        ssize_t r = recv( fd, p, n, 0 );
        if( r>0 ){
            p += r;
            n -= r;
        }
        else if( r==0 ){
            error = "the node closed the connection";
            return false;
        }
        else if( errno!=EINTR ){
            error = ( errno==EAGAIN || errno==EWOULDBLOCK ) ? string( "incomplete frame from the node (time-out)" )
                                                             : string( "receive error: " )+strerror( errno );
            return false;
        }
    }
    return true;
}


int plrsModuleNetDAQ::ReceiveOne( int timeout_ms ){

    if( fd<0 )
        return -1;

    struct pollfd p = { fd, POLLIN, 0 };
    int n = poll( &p, 1, timeout_ms );
    if( n==0 || ( n<0 && errno==EINTR ) )
        return 0;
    if( n<0 ){
        Fail( string( "poll: " )+strerror( errno ) );
        return -1;
    }

    unsigned char head[HEADER_SIZE];
    Header h;
    if( !ReadExact( head, HEADER_SIZE ) ){
        Fail( error );
        return -1;
    }
    if( !Decode( head, h ) ){
        Fail( "protocol error: bad magic number from the node (not a polaris node?)" );
        return -1;
    }
    if( h.version!=VERSION ){
        Fail( "protocol error: node uses protocol version "+std::to_string( h.version )+
              ", polaris "+std::to_string( VERSION ) );
        return -1;
    }
    last_rx = Clock::now();
    ping_pending = false;

    if( h.type==DATA ){
        if( h.length>max_event_size ){
            Fail( "event of "+std::to_string( h.length )+" bytes is larger than max_event_size = "+
                  std::to_string( max_event_size ) );
            return -1;
        }
        HandleData( h );
        return fd<0 ? -1 : 1;
    }

    if( h.length>(64u<<20) ){
        Fail( "protocol error: "+string( TypeName( h.type ) )+" frame of "+std::to_string( h.length )+" bytes" );
        return -1;
    }
    scratch.resize( h.length );
    if( h.length>0 && !ReadExact( scratch.data(), h.length ) ){
        Fail( error );
        return -1;
    }
    string text( scratch.begin(), scratch.end() );

    switch( h.type ){
        case ACK :
        case NAK :
            if( waiting && h.sequence==waiting_seq ){
                reply_type = h.type;
                reply_text = Trim( text );
            }
            else if( !( h.sequence==ping_seq && h.type==ACK ) )
                Print( "unexpected "+string( TypeName( h.type ) )+" for sequence "+std::to_string( h.sequence )+
                       ( text.empty() ? "" : ": "+Trim( text ) )+"\n", DEBUG );
            break;
        case LOG :
            Print( "node: "+Trim( text )+"\n", INFO );
            break;
        default :
            Print( "Warning: ignoring "+string( TypeName( h.type ) )+" frame (type "+std::to_string( h.type )+
                   ") from the node\n", ERR );
    }
    return 1;
}


plrsNetEvent* plrsModuleNetDAQ::TakeFree(){
    void* p = PullFromBuffer();
    if( p!=0 && p==eor )        // the end-of-run marker came back: keep it aside
        p = PullFromBuffer();
    return reinterpret_cast<plrsNetEvent*>( p );
}


void plrsModuleNetDAQ::HandleData( const Header& h ){

    if( spare==0 )
        spare = TakeFree();

    if( spare==0 ){
        // Only outside Run() (e.g. data sent between STOP and its ACK while every buffer is
        // still downstream): read and drop it.
        scratch.resize( h.length );
        if( h.length>0 && !ReadExact( scratch.data(), h.length ) ){
            Fail( error );
            return;
        }
        ++n_dropped;
    }
    else{
        if( h.length>0 && !ReadExact( spare->data, h.length ) ){
            Fail( error );
            return;
        }
        spare->flags = 0;
        spare->size = h.length;
        spare->sequence = h.sequence;
        spare->time_ms = ctrl->GetMSTimeStamp();
        spare->source = GetID();
        if( AcceptEvent( spare ) ){
            PushToBuffer( next_addr, spare );
            spare = 0;
        }
        else
            ++n_dropped;
    }

    if( have_seq && h.sequence!=last_seq+1 )
        n_gaps += uint32_t( h.sequence-last_seq-1 );
    have_seq = true;
    last_seq = h.sequence;
    ++n_events;
    n_bytes += h.length;
}


bool plrsModuleNetDAQ::Transact( uint16_t type, const string& payload, double timeout, string* reply ){

    uint32_t seq = ++cmd_seq;
    if( !SendFrame( type, payload, seq ) )
        return false;

    waiting = true;
    waiting_seq = seq;
    reply_type = 0;
    reply_text.clear();
    Clock::time_point deadline = Clock::now() + std::chrono::milliseconds( int( timeout*1000 ) );

    while( reply_type==0 ){
        double left = Seconds( deadline-Clock::now() );
        if( left<=0 ){
            waiting = false;
            error = "no reply from the node to "+string( TypeName( type ) )+" within "+
                    std::to_string( int( timeout ) )+" s";
            return false;
        }
        if( ReceiveOne( std::min( 200, int( left*1000 )+1 ) )<0 ){
            waiting = false;
            return false;       // error set by ReceiveOne
        }
        ctrl->UpdateWDTimer( 2 );   // our own time-out applies, not polaris' state time-out
    }
    waiting = false;
    if( reply )
        *reply = reply_text;
    if( reply_type==NAK ){
        error = "the node refused "+string( TypeName( type ) )+( reply_text.empty() ? "" : ": "+reply_text );
        return false;
    }
    return true;
}


void plrsModuleNetDAQ::CheckKeepAlive(){
    if( keepalive<=0 || fd<0 )
        return;
    Clock::time_point now = Clock::now();
    if( !ping_pending ){
        if( Seconds( now-last_rx )>keepalive ){
            ping_seq = ++cmd_seq;
            if( !SendFrame( PING, "", ping_seq ) ){
                Fail( error );
                return;
            }
            ping_pending = true;
            ping_sent = now;
        }
    }
    else if( Seconds( now-ping_sent )>keepalive ){
        Fail( "no answer from the node for "+std::to_string( int( Seconds( now-last_rx ) ) )+" s" );
    }
}
