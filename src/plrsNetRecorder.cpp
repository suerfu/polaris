#include "plrsNetRecorder.h"

#include <algorithm>
#include <chrono>
#include <sstream>

using namespace plrsNet;
using std::string;


extern "C" plrsNetRecorder* create_plrsNetRecorder( plrsController* c ){ return new plrsNetRecorder(c); }

extern "C" void destroy_plrsNetRecorder( plrsNetRecorder* p ){ delete p; }


plrsNetRecorder::plrsNetRecorder( plrsController* c ) : plrsStateMachine( c ){
    next_addr = -1;
    eor_timeout = 60;
    n_events = n_bytes = 0;
}


plrsNetRecorder::~plrsNetRecorder(){}


void plrsNetRecorder::Configure(){

    ConfigParser* cp = GetConfigParser();
    string path = "/module/"+GetModuleName()+"/";

    string next = cp->GetString( path+"next", cp->GetString( path+"next_module", "" ) );
    next_addr = next=="" ? -1 : ctrl->GetIDByName( next );
    if( next!="" && next_addr<0 )
        Print( "Warning: no module named '"+next+"'; events go back to where they came from\n", ERR );
    eor_timeout = cp->GetDouble( path+"eor_timeout", eor_timeout );

    filename = cp->GetString( "/cmdl/output", "" );
    if( filename=="" )
        filename = cp->GetString( "/cmdl/file", "" );
    if( filename=="" )
        filename = cp->GetString( path+"output", cp->GetString( path+"file", "" ) );

    if( filename=="" ){
        Print( "no output file given: events are only counted\n", INFO );
        return;
    }
    output_file.open( filename, std::ios::out | std::ios::binary | std::ios::trunc );
    if( !output_file ){
        Print( "Error: cannot open "+filename+" for writing\n", ERR );
        SetStatus( ERROR );
        return;
    }
    Print( "writing events to "+filename+"\n", INFO );

    // the configuration of the run, as a CONFIGURE frame at the start of the file
    string config = cp->GetConfigFileTxt();
    Header h;
    h.type = CONFIGURE;
    h.length = config.size();
    unsigned char head[HEADER_SIZE];
    Encode( h, head );
    output_file.write( reinterpret_cast<char*>( head ), HEADER_SIZE );
    output_file.write( config.data(), config.size() );
}


void plrsNetRecorder::Deconfigure(){
    if( output_file.is_open() )
        output_file.close();
}


void plrsNetRecorder::PreRun(){
    sources.clear();
    n_events = n_bytes = 0;
    idle.Reset();
}


void plrsNetRecorder::Write( plrsNetEvent* ev ){
    if( !output_file.is_open() )
        return;
    Header h;
    h.type = DATA;
    h.length = ev->size;
    h.sequence = ev->sequence;
    unsigned char head[HEADER_SIZE];
    Encode( h, head );
    output_file.write( reinterpret_cast<char*>( head ), HEADER_SIZE );
    output_file.write( ev->data, ev->size );
    if( !output_file ){
        Print( "Error: writing "+filename+" failed (disk full?)\n", ERR );
        SetStatus( ERROR );
    }
}


bool plrsNetRecorder::ProcessOne(){
    plrsNetEvent* ev = reinterpret_cast<plrsNetEvent*>( PullFromBuffer() );
    if( ev==0 )
        return false;
    if( ev->flags & plrsNetEvent::END_OF_RUN )
        sources[ ev->source ] = true;
    else{
        if( sources.find( ev->source )==sources.end() )
            sources[ ev->source ] = false;
        Write( ev );
        ++n_events;
        n_bytes += ev->size;
    }
    PushToBuffer( next_addr>=0 ? next_addr : ev->source, ev );
    return true;
}


void plrsNetRecorder::Run(){
    if( ProcessOne() )
        idle.Reset();
    else
        idle.Wait();
}


void plrsNetRecorder::PostRun(){

    // The DAQ modules are stopping at the same time and may still be receiving the last data
    // of the node: keep writing until each of them has sent its end-of-run marker.
    // Without any event this run (e.g. a DAQ module failed to start), wait only briefly.
    typedef std::chrono::steady_clock Clock;
    Clock::time_point t0 = Clock::now();
    plrsBackoff wait;
    for( ;; ){
        double limit = sources.empty() ? std::min( 1.0, eor_timeout ) : eor_timeout;
        Clock::time_point deadline = t0 + std::chrono::milliseconds( int( limit*1000 ) );
        bool done = true;
        for( auto& s : sources )
            done = done && s.second;
        if( done && sources.size()>0 ){
            while( ProcessOne() ){}     // anything still queued behind the markers
            break;
        }
        if( ProcessOne() ){
            wait.Reset();
            continue;
        }
        if( Clock::now()>deadline ){
            if( !sources.empty() )
                Print( "Warning: end-of-run marker not received; the last events may be missing\n", ERR );
            break;
        }
        ctrl->UpdateWDTimer( 2 );
        wait.Wait();
    }
    if( output_file.is_open() )
        output_file.flush();

    std::stringstream ss;
    ss << "recorded " << n_events << " events, " << n_bytes << " bytes";
    Print( ss.str()+"\n", INFO );
}
