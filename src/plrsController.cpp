#include "plrsController.h"
#include "plrsModuleInput.h"
#include "plrsModuleInterface.h"
#include "plrsBackoff.h"

#include <cstdlib>
#include <unistd.h>
#include <dlfcn.h>
#include <iostream>

#include <atomic>
#include <csignal>
#include <cstring>
#include <map>
#include <mutex>
#include <pthread.h>
#include <string>
#include <thread>


namespace {

// Path of the libpolaris that is running, for modules without lib (built-in modules). A plain
// dlopen("libpolaris.so") could pick up another installed copy, e.g. an older version in
// /usr/local/lib when polaris runs from its build directory.
std::string ThisLibrary(){
    Dl_info info;
    if( dladdr( reinterpret_cast<void*>( &ThisLibrary ), &info ) && info.dli_fname && info.dli_fname[0] )
        return info.dli_fname;
    return "libpolaris.so";
}

}

using namespace std;


namespace {

// Number of the termination signal (SIGINT, SIGTERM, SIGHUP) received, 0 if none.
std::atomic<int> stop_signal{ 0 };


// Ctrl+C (SIGINT), kill (SIGTERM) and a closed terminal (SIGHUP) request a normal stop:
// the run ends, modules clean up and files are closed. A second signal ends the program at once.
//
// The signals are blocked in every thread and received by one dedicated thread with sigwait().
// No signal handler interrupts the module threads, so system calls in modules (hardware
// libraries, sockets, sleeps) never fail with EINTR because of Ctrl+C.
//
// Must run before any other thread is created: threads inherit the signal mask of their creator.
void InstallSignalHandling(){

    static std::once_flag installed;
    std::call_once( installed, [](){

        sigset_t set;
        sigemptyset( &set );
        sigaddset( &set, SIGINT );
        sigaddset( &set, SIGTERM );
        sigaddset( &set, SIGHUP );
        pthread_sigmask( SIG_BLOCK, &set, nullptr );

        std::thread( [set](){
            int sig = 0;
            while( sigwait( &set, &sig )==0 ){
                if( stop_signal.exchange( sig )==0 ){
                    continue;   // first signal: the controller stops the run in CheckStopFlag
                }
                // second signal: terminate with the default action of the signal
                std::cerr << "\nSecond " << strsignal( sig ) << " signal received, exiting immediately" << std::endl;
                signal( sig, SIG_DFL );
                sigset_t one;
                sigemptyset( &one );
                sigaddset( &one, sig );
                pthread_sigmask( SIG_UNBLOCK, &one, nullptr );
                raise( sig );
                std::_Exit( 128+sig );
            }
        } ).detach();
    } );
}

}

#ifndef POLARIS_VERSION
#define POLARIS_VERSION "unknown"   // normally set by CMake from project(VERSION)
#endif

string plrsController::GetVersion(){ return POLARIS_VERSION; }

plrsController::plrsController( ConfigParser* m) : cparser(m){

    Print( "Constructing polaris controller\n", DEBUG);

    InstallSignalHandling();    // before any module thread is started

    bool found = false;

    state = NUL;    // initial default state

    pthread_mutex_init( &mux_state, 0);
    pthread_mutex_init( &mux_fsm, 0);
    pthread_mutex_init( &mux_buffer, 0);
    pthread_mutex_init( &mux_cmd, 0);
    pthread_mutex_init( &mux_time, 0);
    pthread_mutex_init( &mux_flag, 0);

    Module ctrl;
    //ctrl.buffer = circular_buffer< void* >();
    //ctrl.buffer_cmd = circular_buffer<string>();
    ctrl.fsm = 0;
    ctrl.thread = 0;
    module.push_back( ctrl);
    module_table[ "ctrl" ] = 0;

    if( !cparser->GetBool("/cmdl/disable-input", false) && !cparser->GetBool("/cmdl/no-input", false) ){
        InsModule( new plrsModuleInput( this ), "input" );
    }

    start_time = 0;

    max_run_time = cparser->GetInt("/cmdl/time", &found);    // obtains daq running time.
    if( found){
        Print( "Maximum run-time is " + cparser->GetString("/cmdl/time") + " seconds\n", DEBUG);
    }
    else{
        Print( "Maximum run-time is 1 week\n", DEBUG);
        max_run_time = 604800;
    }

    // time allowed for the modules to change state: commandline, then config file, then default
    state_timeout = DEFAULT_STATE_TIMEOUT;
    const char* timeout_keys[] = { "/cmdl/state-timeout", "/cmdl/state_timeout", "/state_timeout" };
    for( const char* key : timeout_keys ){
        if( !cparser->Find( key ) )
            continue;
        int t = cparser->GetInt( key, &found );
        if( found && t>0 ){
            state_timeout = t;
        }
        else{
            Print( "Invalid "+string(key)+" = '"+cparser->GetString(key)+"' (must be a positive number of seconds), using "
                   +std::to_string( state_timeout )+" s\n", ERR);
        }
        break;
    }
    Print( "Modules have "+std::to_string( state_timeout )+" seconds to change state\n", DEBUG);

    stop_flag = false;
    start_time_ms = std::chrono::steady_clock::now();
    live_time = std::chrono::steady_clock::duration::zero();
    live_clock_running = false;
}

plrsController::~plrsController(){

    if( GetState()!=ERROR )
        while( !ChangeState(END) ); // wait for state to update.

    for( int i=module.size()-1; i>0; --i){
        if( module[i].fsm != 0 ){
            RmModule(i);
        }
    }
    Print( "Good bye!\n", INFO);
}



int plrsController::StateLoop(){

    Print( "Loading modules...\n", INFO);
    LoadModules();
    Print( "Modules loaded\n\n", DETAIL);

    DAQSTATE nxt;

    // Check often (at least every 10 ms) so that a transition, quit, Ctrl+C, pause or the -t
    // limit is handled at once, but without spinning while nothing happens.
    plrsBackoff idle( 10000 );

    while( 1 ){

        if( GetState()==END ){
            return 0;
        }
        else if( GetState()==ERROR ){
            ChangeState( ERROR );
            return 1;
        }
        
        nxt = GetNextState();

        if( nxt==ERROR ){
            string names = ModulesInError();
            Print( "Error in module(s): "+( names.empty() ? string("unknown") : names )+", stopping\n\n", ERR);
            SetState( ERROR );
            continue;
        }

        DAQSTATE before = GetState();

        switch( GetState() ){

            case NUL :

                if( nxt==NUL )
                    break;

                else if( nxt==INIT ){
                    Print( "Initializing modules...\n", INFO);
                    if ( !ChangeState( INIT ) ){
                        Print( "Error initializing modules\n\n", ERR);
                        SetState( ERROR );
                    }
                    else{
                        Print( "Modules initialized\n\n", INFO);
                    }
                }
                else{
                    SetState( ERROR );
                    Print( "Invalid state transition from NULL to "+GetStateName( nxt )+"\n\n", ERR);
                }
                break;

            case INIT :

                if( nxt==INIT )
                    break;

                else if( nxt==CONFIG ){
                    Print( "Configuring modules...\n", INFO);

                    if( !ChangeState( CONFIG ) ){
                        Print( "Error configuring modules\n\n", ERR);
                        SetState( ERROR );
                    }
                    else{
                        Print( "Modules configured\n\n", DETAIL);
                    }
                }
                else if( nxt==END ){
                    Print( "Deinitializing modules...\n", INFO);
                    if( !ChangeState( END ) ){
                        Print( "Error cleaning up modules\n\n", ERR);
                        SetState( ERROR );
                    }
                    else{
                        Print( "Modules deinitialized\n\n", DETAIL);
                    }
                }
                else{
                    SetState( ERROR );
                    Print( "Invalid state transition from INIT to "+GetStateName( nxt )+"\n\n", ERR);
                }
                break;

            case CONFIG :

                if( nxt==CONFIG )
                    break;

                else if( nxt==RUN ){
                    start_time = GetTimeStamp();
                    StartLiveClock( true );
                    Print( "Run starting...\n", INFO);
                    if( !ChangeState( RUN ) ){
                        Print( "Error starting run\n\n", ERR);
                        SetState( ERROR );
                    }
                    else{
                        Print( "Run started\n\n", DETAIL);
                    }
                }
                else if( nxt==INIT ){
                    Print( "Deconfiguring modules...\n", INFO);
                    if( !ChangeState( INIT ) ){
                        Print( "Error deconfiguring modules\n\n", ERR);
                        SetState( ERROR );
                    }
                    else{
                        Print( "Modules deconfigured\n\n", DETAIL);
                    }
                }
                else{
                    Print( "Invalid state transition from CONFIG to "+GetStateName( nxt )+"\n\n", ERR);
                    SetState( ERROR );
                }
                break;

            case RUN :

                if( nxt==RUN )
                    break;

                else if( nxt==RUN_PAUSE ){
                    StopLiveClock();
                    Print( "Pausing...\n", INFO);
                    if( !ChangeState( RUN_PAUSE ) ){
                        Print( "Error pausing...\n\n", ERR);
                        SetState( ERROR );
                    }
                    else{
                        Print( "Run paused\n\n", INFO);
                    }
                }
                else if( nxt==CONFIG ){
                    StopLiveClock();
                    Print( "Stopping run...\n", INFO);
                    if( !ChangeState( CONFIG ) ){
                        Print( "Error stopping run\n\n", ERR);
                        SetState( ERROR );
                    }
                    else{
                        Print( "Run stopped\n\n", DETAIL);
                    }
                }
                else{
                    Print( "Invalid state transition from RUN to "+GetStateName( nxt )+"\n\n", ERR);
                    SetState( ERROR );
                }
                break;

            case RUN_PAUSE :

                if( nxt==RUN_PAUSE )
                    break;

                else if( nxt==RUN ){
                    StartLiveClock( false );
                    Print( "Resuming run...\n", INFO);
                    if( !ChangeState( RUN ) ){
                        Print( "Error resuming run...\n\n", ERR);
                        SetState( ERROR );
                    }
                    else{
                        Print( "Run resumed\n\n", DETAIL);
                    }
                }
                else if( nxt==CONFIG ){
                    StopLiveClock();
                    Print( "Stopping run...\n", INFO);
                    if( !ChangeState( CONFIG ) ){
                        Print( "Error stopping run\n\n", ERR);
                        SetState( ERROR );
                    }
                    else{
                        Print( "Run stopped\n\n", DETAIL);
                    }
                }
                else{
                    Print( "Invalid state transition from RUN_PAUSE to "+GetStateName( nxt )+"\n\n", ERR);
                    SetState( ERROR );
                }
                break;


            case END :

                if( !ChangeState( END )){
                    Print( "Error cleaning up\n\n", ERR);
                    SetState( ERROR );
                }
                break;

            case ERROR:
                ChangeState( ERROR );
                break;

            default:
                break;
        }

        CommandHandler();
        if( GetState()!=before )
            idle.Reset();       // something happened: check again at once
        else
            idle.Wait();
    }
}



void plrsController::StartLiveClock( bool reset ){
    pthread_mutex_lock( &mux_time);
        if( reset )
            live_time = std::chrono::steady_clock::duration::zero();
        live_since = std::chrono::steady_clock::now();
        live_clock_running = true;
    pthread_mutex_unlock( &mux_time);
}



void plrsController::StopLiveClock(){
    pthread_mutex_lock( &mux_time);
        if( live_clock_running )
            live_time += std::chrono::steady_clock::now() - live_since;
        live_clock_running = false;
    pthread_mutex_unlock( &mux_time);
}



double plrsController::GetLiveTime(){
    std::chrono::steady_clock::duration t;
    pthread_mutex_lock( &mux_time);
        t = live_time;
        if( live_clock_running )
            t += std::chrono::steady_clock::now() - live_since;
    pthread_mutex_unlock( &mux_time);
    return std::chrono::duration<double>( t ).count();
}



unsigned int plrsController::GetTimeStamp(){
    unsigned int t;
    pthread_mutex_lock( &mux_time);
        t = time(0);    // mark Better to use a robust and system-independent way.
    pthread_mutex_unlock( &mux_time);
    return t;
}



ConfigParser* plrsController::GetConfigParser(){
    return cparser;
}



void plrsController::LoadModules(){

    Print( "Searching config file for list of modules...\n", DEBUG);
    std::map< string, vector<string> > mdl = cparser->GetListOfParameters("/module/");
        // mdl contains module names such as /module/daq/, /module/recorder/

    std::map< string, vector<string> >::iterator itr;
    bool found, enabled;
    for( itr=mdl.begin(); itr!=mdl.end(); itr++){
        found = enabled = false;

        enabled = cparser->GetBool( itr->first+"enable", &found);
        if( found && enabled ){

            string libname = cparser->GetString( itr->first+"lib");
            if( libname=="" ){
                Print( "Warning: "+itr->first+" has no library name specified. Using libpolaris as default\n", DETAIL);
                libname = ThisLibrary();
            }

            string fcnname = cparser->GetString( itr->first+"fcn");
            if( fcnname=="" ){
                Print( "Error: no function name in library " + libname + "\n", ERR);
                ChangeState( ERROR );
                return;
            }

            size_t end = itr->first.find_last_of('/');
            size_t beg = itr->first.find_last_of('/', end-1);
            InsModule( libname, fcnname, itr->first.substr( beg+1, end-beg-1) );
        }
    }

    if( GetState()==ERROR ) return;

    string to_print = "Following modules are enabled :\n";
    string sp = "           ";
    for( unsigned int i=0; i<module.size(); ++i){
        if( module[i].fsm!=0 ){
            to_print += sp + " |-"+module[i].fsm->GetModuleName()+"\n";
        }
    }
	to_print += "\n";
    Print( to_print, INFO);

}


// Insert module from library.

void plrsController::InsModule( const string& lib, const string& fcn, const string& modname ){

    Module mod;
    char *error;

    // check whether a library has been opened or not.
    // if opened, get its handle; if not, open and insert the handle.
    //
    mod.handle = LibraryOpen( lib );
    if(  mod.handle==0 ){
        mod.handle = dlopen( lib.c_str(), RTLD_NOW | RTLD_GLOBAL);
        Print( "Opening library "+lib+"...\n", DETAIL);
        if ( !mod.handle ) {
            Print( "Error: cannot open library "+lib+" - "+string(dlerror())+"\n", ERR);
            ChangeState(ERROR);
            return;
        }
        dlerror();
    }

    typedef plrsStateMachine* (*creator) (plrsController*);
    typedef void (*destroyer) (plrsStateMachine*);

    mod.helper_creator = (creator) dlsym( mod.handle, ("create_"+fcn).c_str());
    if ((error = dlerror()) != 0)  {
        Print( "Cannot find creator function create_"+fcn+'\t'+string(error)+"\n", ERR);
        ChangeState(ERROR);
        return;
    }

    mod.helper_destroyer = (destroyer) dlsym( mod.handle, ("destroy_"+fcn).c_str());
    if ( (error=dlerror()) != 0 )  {
        Print( "Cannot find destroyer function destroy_"+fcn+'\t'+string(error)+"\n", ERR);
        ChangeState(ERROR);
        return;
    }

    // initialize aspects of the module.

    pthread_mutex_lock( &mux_buffer);
    pthread_mutex_lock( &mux_cmd);
    pthread_mutex_lock( &mux_fsm);

        mod.libname = lib;
        mod.fcnname = fcn;

        mod.buffer = circular_buffer< void* >();
        mod.buffer_cmd = circular_buffer< plrsCommand >();

        plrsStateMachine* new_fsm = mod.helper_creator( this );
        new_fsm->SetModuleName( modname );
        mod.fsm = new_fsm;

        pthread_t* nthrd = new pthread_t;
        mod.thread = nthrd;

        module.push_back( mod );

        int id = module.size()-1;
        new_fsm->SetID( id );
        module_table[ new_fsm->GetModuleName()] = id;

        pthread_create( nthrd, 0, LaunchStateMachine, new_fsm );

    pthread_mutex_unlock( &mux_fsm);
    pthread_mutex_unlock( &mux_cmd);
    pthread_mutex_unlock( &mux_buffer);

    Print( "Module "+new_fsm->GetModuleName()+" inserted\n", DETAIL);
}



void plrsController::InsModule( plrsStateMachine* p, const string& modname ){
    Module mod;

    mod.handle = 0;
    mod.libname = mod.fcnname = "";
    mod.helper_creator = 0;
    mod.helper_destroyer = 0;
        // since pointer already acquired, add dummy variable.

    pthread_mutex_lock( &mux_buffer);
    pthread_mutex_lock( &mux_cmd);
    pthread_mutex_lock( &mux_fsm);

        mod.fsm = p;
        p->SetModuleName( modname);

        mod.buffer = circular_buffer< void* >();
        mod.buffer_cmd = circular_buffer<plrsCommand>();

        pthread_t* new_thread = new pthread_t;
        mod.thread = new_thread;
        module.push_back( mod);

        int id = module.size()-1;
        p->SetID( id );
        module_table[ p->GetModuleName()] = id;

        pthread_create( new_thread, 0, LaunchStateMachine, p);

    pthread_mutex_unlock( &mux_fsm);
    pthread_mutex_unlock( &mux_cmd);
    pthread_mutex_unlock( &mux_buffer);
}




void plrsController::RmModule( unsigned int ID){
 
    string libname = "";
    void* handle_to_lib = 0;

    pthread_mutex_lock( &mux_fsm);

        if( ID<module.size() ){

            if( module[ID].fsm != 0 ){
    
                Print("Terminating thread " + module[ID].fsm->GetModuleName() + "...\n", DETAIL);
                pthread_join( *module[ID].thread, 0);

                libname = module[ID].libname;
                handle_to_lib = module[ID].handle;

                if( module[ID].handle != 0 ){
                    module[ID].helper_destroyer( module[ID].fsm );

                    module[ID].handle = 0;
                    module[ID].libname = module[ID].fcnname = "";
                    module[ID].helper_creator = 0;
                    module[ID].helper_destroyer = 0;
                    module[ID].fsm = 0;

                }
                else{
                    delete module[ID].fsm;
                    module[ID].fsm = 0;
                }
            }
        }
    pthread_mutex_unlock( &mux_fsm);

    module_table.erase( GetNameByID(ID) );

    if( handle_to_lib!=0 && libname!="" ){
        if( LibraryOpen( libname )==0 ){
            dlclose( handle_to_lib );
            Print( "Closing library " + libname + "...\n", INFO);
        }
    }

}



void* LaunchStateMachine( void* p){

    plrsStateMachine* ptr = (plrsStateMachine*)(p);

    // Module callbacks are protected inside EventLoop. This catches anything else, so that an
    // exception never leaves the thread (which would call std::terminate).
    try{
        ptr->EventLoop();
    }
    catch( const std::exception& e ){
        plrsLogger::Instance().Print( "    "+ptr->GetModuleName()+" : exception: "+e.what()+"\n", ERR );
        ptr->SetStatus( ERROR );
    }
    catch( ... ){
        plrsLogger::Instance().Print( "    "+ptr->GetModuleName()+" : unknown exception\n", ERR );
        ptr->SetStatus( ERROR );
    }

    return 0;
}
// as soon as new thread is created, this function is called.



int plrsController::GetIDByName( const string& s){

    int id = 0;

    pthread_mutex_lock( &mux_fsm);
        map< string, int>::iterator itr = module_table.find( s );
        if( itr==module_table.end() ){
            id = -1;
            Print( "Failed to find module "+s+"\n", ERR);
        }
        else{
            id = module_table[s];
        }
    pthread_mutex_unlock( &mux_fsm);

    return id;
}



string plrsController::GetNameByID( const int a){
    string s;
    pthread_mutex_lock( &mux_fsm);
        map< string, int>::iterator itr;
        for( itr = module_table.begin(); itr!=module_table.end(); ++itr){
            if( itr->second==a)
                s = itr->first;
        }
    pthread_mutex_unlock( &mux_fsm);
    return s;
}

bool plrsController::ChangeState( DAQSTATE s, unsigned int timeout){

    if( GetState()==ERROR )
        s = ERROR;

    stringstream strm;
    strm << "Controller changing state to " << GetStateName(s) << "...\n";
    Print( strm.str(), DEBUG);

    // ask all modules to change state
    pthread_mutex_lock( &mux_fsm);
    	for( unsigned int i=0; i<module.size(); ++i ){
            if( module[i].fsm!=0 )
	    		module[i].fsm->SetState( s );
        }
    pthread_mutex_unlock( &mux_fsm);

    InitializeWDTimer( timeout>0 ? timeout : state_timeout );
    bool consistent = true;
    bool error = false;
    plrsBackoff idle( 10000 );      // check at least every 10 ms

    while( GetWDTimer() > GetSteadyTime() ){
        consistent = CheckStateConsistency();
        if( consistent ){
            SetState( s );
            PrintState( DETAIL);
            Print( "Controller state successfully changed\n", DEBUG);
            return true;
        }

        error = CheckErrorFlag();
        if( error ){
            PrintState( ERR );
            return false;
        }

        CommandHandler();
        idle.Wait();
    }

    Print( "Time out error: not all modules reached state "+GetStateName(s)+" within "
           +std::to_string( timeout>0 ? timeout : state_timeout )+" s"
           +" (increase it with state_timeout in the config file or --state-timeout)\n", ERR);
    PrintState();

    return false;
}



void plrsController::PrintState( VERBOSITY v ){

    stringstream ss;

    int len = 4;    // length of longest module name

    pthread_mutex_lock( &mux_fsm);
        for( unsigned int i=0; i<module.size(); i++)
            if( module[i].fsm!=0 ){
                int l = int(module[i].fsm->GetModuleName().length());
                len = len > l ? len : l;
            }
    pthread_mutex_unlock( &mux_fsm);

    pthread_mutex_lock( &mux_fsm);
        for( unsigned int i=0; i<module.size(); i++){
            if( module[i].fsm==0 )
                ss << "\n\t\t| ctrl" << string(len-4, ' ') << " | ------ | " << GetStateName( GetState() ) << " |\n";
            else{
                int l = module[i].fsm->GetModuleName().length();
                ss << "\t\t| " << module[i].fsm->GetModuleName() << string(len-l, ' ') << " | " << GetStateName( module[i].fsm->GetStatus());
                ss << " | " << GetStateName( module[i].fsm->GetState()) << " |\n";
            }
        }
    pthread_mutex_unlock( &mux_fsm);

    ss << "\n";
    Print( ss.str(), v);
}


void plrsController::PrintBufferStatus( VERBOSITY v ){

    stringstream ss;

    int len = 4;    // length of longest module name

    pthread_mutex_lock( &mux_fsm);
        for( unsigned int i=0; i<module.size(); i++)
            if( module[i].fsm!=0 ){
                int l = int(module[i].fsm->GetModuleName().length());
                len = len > l ? len : l;
            }
    pthread_mutex_unlock( &mux_fsm);

    pthread_mutex_lock( &mux_fsm);
        for( unsigned int i=0; i<module.size(); i++){
            if( module[i].fsm==0 )
                ss << "\n\t\t" << i << " ctrl" << string(len+1-4, ' ') << module[i].buffer.size() << '\n';
            else{
                int l = module[i].fsm->GetModuleName().length();
                ss << "\t\t" << i << ' ' << module[i].fsm->GetModuleName() << string(len+1-l, ' ') << module[i].buffer.size() <<'\n';
            }
        }
    pthread_mutex_unlock( &mux_fsm);

    ss << "\n";
    Print( ss.str(), v);
}



// The flow of state machine is controlled here.
DAQSTATE plrsController::GetNextState( ){

    if( CheckErrorFlag() )
        return ERROR;

    switch( GetState() ){
        case NUL :
            return INIT;

        case INIT :
            if( CheckStopFlag() )
                return END;
            else
                return CONFIG;

        case CONFIG :
            if( CheckStopFlag() )
                return  INIT;
            else
                return  RUN;

        case RUN :
            if( CheckStopFlag() )
                return  CONFIG;
            else if( CheckPauseFlag() )
                return RUN_PAUSE;
            else
                return  RUN;

        case RUN_PAUSE : 
            if( CheckStopFlag() )
                return  CONFIG;
            else if( !CheckPauseFlag() )
                return RUN;
            else
                return RUN_PAUSE;

        case END :
            return  END;

        case ERROR :
            return  ERROR;

             //irrecoverable from error
        default :
            Print( "Controller unrecognized state.\n", ERR);
            break;
    }

    return GetState();
}


void plrsController::SetState( DAQSTATE st){

    if( GetState()==ERROR )
        return;

    pthread_mutex_lock( &mux_state);
        state = st;
    pthread_mutex_unlock( &mux_state);
}


DAQSTATE plrsController::GetState(){
    return state;
}



bool plrsController::CheckStateConsistency(){

    bool consistent = true;

    pthread_mutex_lock( &mux_fsm);
    for( unsigned int i=0; i<module.size(); i++){
        if( module[i].fsm!=0 )
            if( module[i].fsm->GetState()!=module[i].fsm->GetStatus() ){
                consistent = false;
                break;
            }
    }
    pthread_mutex_unlock( &mux_fsm);

    return consistent;
}



string plrsController::ModulesInError(){

    string names;
    pthread_mutex_lock( &mux_fsm);
    for( unsigned int i=0; i<module.size(); i++){
        if( module[i].fsm!=0 && module[i].fsm->GetStatus()==ERROR )
            names += ( names.empty() ? "" : ", " ) + module[i].fsm->GetModuleName();
    }
    pthread_mutex_unlock( &mux_fsm);
    return names;
}



bool plrsController::CheckErrorFlag(){

    bool error = false;

    if( GetState()==ERROR )
        return true;

    pthread_mutex_lock( &mux_fsm);
    for( unsigned int i=0; i<module.size(); i++){
        if( module[i].fsm!=0 )
            if( module[i].fsm->GetStatus()==ERROR ){
                pthread_mutex_lock( &mux_flag);
                    error = true;
                pthread_mutex_unlock( &mux_flag);
                break;
            }
    }
    pthread_mutex_unlock( &mux_fsm);

    return error;
}



bool plrsController::CheckStopFlag(){

    bool stop = false;

    // if stop flag has been set before, return it.
    //
    pthread_mutex_lock( &mux_flag);
        if( stop_flag )
            stop = true;
    pthread_mutex_unlock( &mux_flag);

    if( stop ){
        return true;
    }

    // Ctrl+C, kill or closed terminal: stop as if the user typed quit
    //
    if( int sig = stop_signal.load() ){
        pthread_mutex_lock( &mux_flag);
            stop_flag = true;
        pthread_mutex_unlock( &mux_flag);
        Print( string( strsignal( sig ) )+" received, stopping (repeat to exit immediately)\n", INFO);
        return true;
    }

    // check existing error
    //
    pthread_mutex_lock( &mux_fsm);
    for( unsigned int i=0; i<module.size(); i++){
        if( module[i].fsm!=0 )
            if( module[i].fsm->GetStatus()==ERROR ){
                pthread_mutex_lock( &mux_flag);
                    stop = stop_flag = true;
                pthread_mutex_unlock( &mux_flag);
                SetState( ERROR );
                break;
            }
    }
    pthread_mutex_unlock( &mux_fsm);

    // time out only possible during run.
    //
    if( GetState()==RUN ){
        if ( GetLiveTime() >= max_run_time ) {    // monotonic clock, pauses excluded
            Print( "Maximum run time has passed\n", DEBUG);
            pthread_mutex_lock( &mux_flag);
                stop = stop_flag = true;
            pthread_mutex_unlock( &mux_flag);
        }
    }

    return stop;
}



int plrsController::PushToBuffer( unsigned int i, void* data){
    int s = -1;

    pthread_mutex_lock( &mux_buffer);
        if( i<module.size() ){
            module[i].buffer.push_back(data);
            s = module[i].buffer.size();
        }
    pthread_mutex_unlock( &mux_buffer );

    return s;
}



void* plrsController::PullFromBuffer( unsigned int i){
    void* p = 0;

    pthread_mutex_lock( &mux_buffer);
        if( i<module.size() ){
            if( (!module[i].buffer.empty()) ){
        	    p = module[i].buffer.front();
    	        module[i].buffer.pop_front();
            }
        }
    pthread_mutex_unlock( &mux_buffer);

	return p;
}



void plrsController::PushCommand( int i, plrsCommand c){
    pthread_mutex_lock( &mux_cmd );
        if( i>=0 && i<int( module.size() ) ){
        	module[i].buffer_cmd.push_back( c );
        }
    pthread_mutex_unlock( &mux_cmd);
}



plrsCommand plrsController::PullCommand( int i){

    plrsCommand cmd;

    pthread_mutex_lock( &mux_cmd);
    	if( i>=0 && i<int( module.size() ) ){
            if( (!module[i].buffer_cmd.empty()) ){
        	    cmd = module[i].buffer_cmd.front();
    	        module[i].buffer_cmd.pop_front();
            }
            else cmd.cmd = "";
        }
        else
            cmd.cmd = "";
    pthread_mutex_unlock( &mux_cmd);

	return cmd;
}



void plrsController::CommandHandler(){
    plrsCommand command = PullCommand(0);

    string cmd = command.cmd;
    int id = command.from;

    if( cmd=="quit" || cmd=="q" ){
        stop_flag = true;
        Print( "Stop signal received\n", INFO);
    }

    else if( cmd=="max-evt" && GetState()==RUN ){
        stop_flag = true;
        Print( "Maximum number of event reached\n", INFO);
    }

    else if( cmd=="stat" ){
        PrintState( INFO );
    }
    else if( cmd=="buff" ){
        PrintBufferStatus( INFO );
    }
    else if( cmd=="pause" ){
        pause_req[id]=cmd;
    }
    else if( cmd=="resume" ){
        pause_req.erase( id );
    }
}


bool plrsController::CheckPauseFlag(){
    return (pause_req.size()!=0);
}


map< string, int > plrsController::GetModuleTable(){
    map< string, int > tab;

    pthread_mutex_lock( &mux_fsm);
        tab = module_table;
    pthread_mutex_unlock( &mux_fsm);

    return tab;
}



void* plrsController::LibraryOpen( const string& libname ){

    void* handle_return = 0;

    vector< Module >::iterator itr;
    pthread_mutex_lock( &mux_fsm);
        for( itr = module.begin(); itr!=module.end(); ++itr){
            if( itr->libname==libname ){
                if( itr->handle!=0 ){
                    handle_return = itr->handle;
                    break;
                }
            }
        }
    pthread_mutex_unlock( &mux_fsm);

    return handle_return;

}
