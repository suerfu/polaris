#ifndef PLRSCONTROLLER_H
    #define PLRSCONTROLLER_H 1

#include <vector>
#include <string>
#include <set>
#include <pthread.h>
#include <chrono>
#include <atomic>

#include "ConfigParser.h"
#include "plrsLogger.h"
#include "plrsStateMachine.h"


void* LaunchStateMachine( void* p);
    //!< Helper function that launches state machines.
    //!< The argument void* pointer is a pointer to plrsStateMachine objects.

class plrsController {

friend class plrsStateMachine;
		//!< Every DAQ object will derive from  plrsStateMachine
        //!< Each module needs to access the inter-module and module-controller interface.

public:

    plrsController( ConfigParser* parser);
        //!< Constructor. It will initialize mutex variables.

    ~plrsController();
        //!< Destructor. Will clear the state machine vector and release libraries.

    static std::string GetVersion();

	int StateLoop();
        //!< Returns 0 if the program ended normally, 1 if it stopped because of an error.
        //!< Main function. Make each installed modules transition between different states.

    unsigned int GetTimeStamp();
        //!< Thread safe way to call time(0)  and returns time since Linux epoch.
        //!< Wall-clock time: use it to date events and files, not to measure durations.

    unsigned int GetMSTimeStamp(){
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_time_ms).count();
    }
        //!< Milliseconds since the controller was created, from a monotonic clock
        //!< (not affected when the system clock is changed).

    double GetLiveTime();
        //!< Seconds the current (or last) run has spent in RUN, without the time paused.
        //!< Monotonic clock. This is what the -t limit is compared with.

    static unsigned int GetSteadyTime(){
        return std::chrono::duration_cast<std::chrono::seconds>( std::chrono::steady_clock::now().time_since_epoch() ).count();
    }
        //!< Seconds of a monotonic clock, unaffected by changes of the system time. Used by the watchdog.

    unsigned int GetWDTimer(){ return wdtimer.load();}
        //!< Returns the time at which the watchdog expires (in GetSteadyTime() seconds).

    unsigned int GetWDRemainingTime(){
        unsigned int t = wdtimer.load();
        unsigned int now = GetSteadyTime();
        return t>now ? t-now : 0;
    }
        //!< Returns the seconds left before the watchdog expires, 0 if it has expired.

    void UpdateWDTimer( unsigned int n = 2){
        unsigned int t = wdtimer.load();
        unsigned int now = GetSteadyTime();
        // compare-and-swap, so that concurrent updates from several modules are not lost:
        // if another module extended the timer in between, t is reloaded and checked again.
        while( t>now && t-now<n ){
            if( wdtimer.compare_exchange_weak( t, t+n ) )
                return;
        }
    }
        //!< If fewer than n seconds are left, extends the watchdog by n seconds, to allow more
        //!< time for a state transition. Can be called from module threads.
        //!< An expired watchdog is not extended.

    ConfigParser* GetConfigParser();
        //!< Returns parameter map.

    //===================== Modules =================

    void LoadModules();
        //!< Load modules specified in the config file with key /module/mod_name

    void InsModule( plrsStateMachine* p, const std::string& modname);
        //!< Dynamically launches a new module as a thread.
        //!< Arguments are the library that contains the module, and the name of the function.

    void InsModule( const std::string& libname, const std::string& fname, const std::string& modname);
        //!< Dynamically launches a new module as a thread.
        //!< Arguments are the library that contains the module, and the name of the function.

    void RmModule( unsigned int i );
        //!< Remove a module using its ID
    
    void RmModule( string modname);
        //!< Remove a module using module name.

    map< string, int> GetModuleTable();
        //!< Return registered module names and ID

    int GetIDByName( const string& module_name);    //!< Returns the index for the given module name. -1 if no module found.

    string GetNameByID( const int a);   //!< Given the id of the module, return it's name

    template <class T>
    void Print( T, VERBOSITY);

private:

    ConfigParser* cparser;  //!< Configuration parser to store user parameters.

    vector< Module > module;    //!< Polaris modules.

    void* LibraryOpen( const string& libname);
        //!< keeps track of open libraries. If library is already open, return handle to it.

    map< string, int> module_table;

    std::atomic<unsigned int> wdtimer{0};
        //!< Watchdog timer. When this timer is hit, timeout error is issued.
        //!< Atomic: written by module threads (UpdateWDTimer) and read by the controller thread.

    unsigned int state_timeout;
        //!< Seconds every module has to reach a new state before the controller reports a time-out
        //!< (default DEFAULT_STATE_TIMEOUT). Set with `state_timeout = 60` at the top level of the
        //!< configuration file, or `--state-timeout 60` on the commandline.

    static constexpr unsigned int DEFAULT_STATE_TIMEOUT = 30;

    void InitializeWDTimer( unsigned int n ){ wdtimer = GetSteadyTime() + n + 1; }
        //!< +1 because the timestamp counts whole seconds: at least n full seconds are allowed.

    // ============ DAQ state-related ====================

    DAQSTATE state; //!< The global DAQ state.

    bool ChangeState( DAQSTATE foo, unsigned int timeout=0);
        //!< Changes the state of all registered state machines and waits until all of them reached it.
        //!< Returns false if a module reports an error or the modules do not reach the state within
        //!< timeout seconds (0 means state_timeout).

    DAQSTATE GetState();
        //!< Returns current state;

    void SetState( DAQSTATE st);
        //!< Set global state. Cannot be used to reset error state.

    DAQSTATE GetNextState();
        //!< Sets the next state.

    std::map< int, std::string > pause_req;

    bool CheckPauseFlag();

    std::string ModulesInError();   //!< Names of the modules whose status is ERROR, comma separated.

    bool CheckErrorFlag();   //!< Return whether an error condition exists, either in global state or in any of registered modules.

    bool CheckStateConsistency();   //!< Return whether an error condition exists, either in global state or in any of registered modules.

    bool CheckStopFlag();   //!< Return whether DAQ should stop. Will be probed during event loop.

    unsigned int start_time;    //!< Start time of DAQ
    unsigned int max_run_time;  //!< Maximum running time of DAQ

    std::chrono::steady_clock::time_point start_time_ms;   //!< origin of GetMSTimeStamp()

    // live time of the run (time in RUN without pauses), guarded by mux_time
    std::chrono::steady_clock::duration live_time;      //!< accumulated before the last start/resume
    std::chrono::steady_clock::time_point live_since;   //!< last start/resume
    bool live_clock_running;

    void StartLiveClock( bool reset );  //!< run starts (reset) or resumes
    void StopLiveClock();               //!< run pauses or stops

    bool stop_flag;         //!< Set to true if user types quit or q.

    void PrintState( VERBOSITY v = ERR ); //!< print the states of all current modules

    void PrintBufferStatus( VERBOSITY v = ERR ); //!< print the occupancies of circular buffers of different modules

    // ============ inter-module communication ====================


	int PushToBuffer( unsigned int i, void* data);  //!< Pushes raw pointer into buffer denoted by index i.
                                                	//!< If invalid data or index, return -1.

    void* PullFromBuffer( unsigned int i);  //!< Pulls one raw pointer from buffer denoted by index i.
                                        	//!< 0 is returned if empty, out of range, or invalid caller.

    void PushCommand( int i, plrsCommand c);  //!< Pushes command into stack.

    plrsCommand PullCommand( int i); //!< Gets one command from command stack.

    void CommandHandler();          //!< Called in the event loop to handle commands from IO and other modules.

    // ============= thread-safe ================


    pthread_mutex_t mux_state;  //!< Protect controller's own state.
    pthread_mutex_t mux_fsm;    //!< Protect state machine access and control.
    pthread_mutex_t mux_buffer; //!< Protect data buffer.
    pthread_mutex_t mux_cmd;    //!< Protect command stack.
    pthread_mutex_t mux_time;   //!< Guard time-stamp
    pthread_mutex_t mux_flag;   //!< mutex to protect stop flag

};

template <class T>
void plrsController::Print( T t, VERBOSITY v){
    plrsLogger::Instance().Print( t, v);
}

#endif
