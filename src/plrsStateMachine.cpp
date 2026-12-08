#include "plrsStateMachine.h"
#include "plrsBackoff.h"

#include <exception>
#include <sstream>
#include <unistd.h>



string GetStateName( DAQSTATE state ){

    switch( state ){
        case NUL : return "NULL  ";
        case INIT : return "INIT  ";
        case CONFIG : return "CONFIG";
        case RUN : return "RUN   ";
        case RUN_PAUSE : return "PAUSE ";
        case END : return "END   ";
        case ERROR : return "ERROR ";
        default : return "UNKNOWN";
    }
}



plrsStateMachine::plrsStateMachine( plrsController* h ) :  module_name("tbd"), state(NUL), status(NUL), ctrl(h) {
    cparser = h->GetConfigParser();
    //addr_prv = -1;
    //addr_nxt = -1;
}



plrsStateMachine::~plrsStateMachine(){}



DAQSTATE plrsStateMachine::GetState(){ return state.load(); }



DAQSTATE plrsStateMachine::GetStatus(){ return status.load(); }



void plrsStateMachine::SetState(DAQSTATE s){ state.store( s ); }



void plrsStateMachine::SetStatus(DAQSTATE s){ status.store( s ); }



DAQSTATE plrsStateMachine::WaitForState( DAQSTATE s, int max_try){

    // Waiting for ERROR has no time limit. Otherwise give up after max_try seconds
    // (max_try used to count checks made once per second).
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds( max_try );
    plrsBackoff idle( 10000 );      // check at least every 10 ms

    while( GetState()!=s ){
        if( s!=ERROR && std::chrono::steady_clock::now() >= deadline )
            return ERROR;
        idle.Wait();
    }
    return s;
}



int plrsStateMachine::PushToBuffer( unsigned int i, void* data ){ return ctrl->PushToBuffer( i, data);}



void* plrsStateMachine::PullFromBuffer(){ return ctrl->PullFromBuffer( ID);}



void* plrsStateMachine::PullFromBuffer( DAQSTATE st){
    plrsBackoff idle;   // each call starts in the fast phase: returns at once when data comes
    while( GetState()==st ){
        void* p = PullFromBuffer();
        if( p!=0 )
            return p;
        idle.Wait();
    }
    return 0;
}



void plrsStateMachine::PushCommand( unsigned int i, string c){
    plrsCommand cmd;
    cmd.cmd = c;
    cmd.from = ID;
    return ctrl->PushCommand( i, cmd);
}



void plrsStateMachine::PushCommand( unsigned int i, plrsCommand cmd){
    cmd.from = ID;
    return ctrl->PushCommand( i, cmd);
}



void plrsStateMachine::SendUserCommand( string in){

    string dir, par;

    size_t found = in.find( "/" );

    if( found != string::npos ){

        size_t found2 = in.find( "/", found+1);

        if( found2 != string::npos ){
            dir = in.substr( found+1, found2-found-1);
            par = in.substr( found2+1, string::npos);
        }
    }

    if( dir == "" )
        PushCommand( 0, in);

    else{
        int id = ctrl->GetIDByName( dir );
        if( id != -1 ){
            PushCommand( id, par);
            stringstream st;
            st << "Sending command " << par << " to module " + dir + " ID " << id << "\n";
            Print( st.str(), ERR);
        }
    }
}



plrsCommand plrsStateMachine::PullCommand(){
    return ctrl->PullCommand( ID );
}



void plrsStateMachine::SendPauseReq(){
    PushCommand( 0, "pause");
}


void plrsStateMachine::ClearPauseReq(){
    PushCommand( 0, "resume");
}


void plrsStateMachine::EventLoop(){

    bool ok_to_exit = false;

    bool running = false;
    bool configured = false;
    bool initialized = false;

    bool invalid_transition = false;

    plrsBackoff idle( 10000 );  // react to a new state within ~10 ms without spinning

    while( !ok_to_exit ){

        DAQSTATE status_before = GetStatus();

        // state machine evolution: switch condition on current module's status
        // when global state changes, take certain actions and change status as well.

        switch( GetStatus() ){

            case NUL :
                switch( GetState() ){
                    case NUL :
                        break;
                    case INIT :
                        Call( &plrsStateMachine::Initialize, "Initialize" );
                        initialized = true;
                        if( GetStatus()!=ERROR ){
                            SetStatus( INIT );
                        }
                        else{
                            Print("Failed to initialize\n", ERR);
                            SetStatus( ERROR );
                        }
                        break;
                    case ERROR :    // error from other modules.
                        SetStatus( ERROR );
                        break;
                    default :
                        invalid_transition = true;
                        break;
                }
                break;

            case INIT :

                switch( GetState() ){
                    case INIT :
                        break;
                    case CONFIG :
                        module_table = ctrl->GetModuleTable();
                        Call( &plrsStateMachine::Configure, "Configure" );
                        configured = true;
                        if( GetStatus()!=ERROR ){
                            SetStatus(CONFIG);
                        }
                        else{
                            Print( "Failed to configure\n", ERR);
                            SetStatus( ERROR );
                        }
                        break;
                    case END : 
                        Call( &plrsStateMachine::Deinitialize, "Deinitialize" );
                        initialized = false;
                        SetStatus( END );
                        break;
                    case ERROR : 
                        SetStatus( ERROR );
                        break;
                    default : 
                        invalid_transition = true;
                        break;
                }
                break;

            case CONFIG :
                switch( GetState() ){
                    case CONFIG :
                        break;
                    case INIT : 
                        Call( &plrsStateMachine::Deconfigure, "Deconfigure" );
                        configured = false;
                        if( GetStatus()!=ERROR){
                            SetStatus( INIT );
                        }
                        else{
                            Print( "Failed to deconfigure\n", ERR);
                            SetStatus( ERROR );
                        }
                        break;
                    case RUN :
                        Call( &plrsStateMachine::PreRun, "PreRun" );
                        if( GetStatus()!=ERROR ){
                            SetStatus( RUN );
                        }
                        else{
                            Print( "Error while starting run\n", ERR);
                            SetStatus( ERROR );
                        }
                        break;
                    case ERROR :
                        SetStatus( ERROR );
                        break;
                    default :
                        invalid_transition = true;
                        break;
                }
                break;

            case RUN :
                // running stays true until PostRun() has been called, also when the run ends
                // with an error: the ERROR branch below then calls it (e.g. to stop hardware).
                running = true;
                RunLoop();
                Print(GetModuleName()+" run finished\n", INFO);

                if( GetStatus()==ERROR )
                    break;

                switch( GetState() ){
                    case CONFIG :
                        running = false;
                        Call( &plrsStateMachine::PostRun, "PostRun" );
                        if( GetStatus()!=ERROR ){
                            SetStatus( CONFIG );
                        }
                        else{
                            Print( "Error finishing the run\n", ERR);
                            SetStatus( ERROR );
                        }
                        break;
                    case ERROR :
                        SetStatus( ERROR );
                        break;
                    case RUN :
                        break;
                    default :
                        invalid_transition = true;
                        break;
                }
                break;

            case END :
                ok_to_exit = true;
                SetStatus( END );
                break;

            case ERROR :    // if module itself is in error state
                ok_to_exit = true;
                WaitForState( ERROR );  // wait for controller to realize
                // clean up; a failing callback is reported and the next one still runs
                if( running ){
                    running = false;
                    Call( &plrsStateMachine::PostRun, "PostRun" );
                }
                if( configured )
                    Call( &plrsStateMachine::Deconfigure, "Deconfigure" );
                if( initialized )
                    Call( &plrsStateMachine::Deinitialize, "Deinitialize" );
                break;

            default:
                invalid_transition = true;
                SetStatus( ERROR );
                break;
        }

        if( invalid_transition ){
            Print( "Invalid state transition from "+GetStateName(GetStatus())+" to "+GetStateName(GetState())+"\n", ERR);
            invalid_transition = false;
        }

        if( GetStatus()!=status_before )
            idle.Reset();       // a transition was made: look for the next one at once
        else
            idle.Wait();
    }

    return;
}


void plrsStateMachine::GetModuleTable(){
    module_table = ctrl->GetModuleTable();
}



void plrsStateMachine::RunLoop(){

    // Call() sets the status to ERROR if a callback throws, which ends the loop.
    while( ( GetState()==RUN || GetState()==RUN_PAUSE ) && GetStatus()!=ERROR ){

        if( GetState()==RUN ){
            if( GetStatus()==RUN_PAUSE ){
                if( !Call( &plrsStateMachine::Resume, "Resume" ) )
                    break;
                SetStatus( RUN );
            }

            if( !Call( &plrsStateMachine::Run, "Run" ) )
                break;
        }
        else{
            if( GetStatus()==RUN ){
                if( !Call( &plrsStateMachine::Pause, "Pause" ) )
                    break;
                SetStatus( RUN_PAUSE );
            }

            if( !Call( &plrsStateMachine::Idle, "Idle" ) )
                break;
        }

        if( !Call( &plrsStateMachine::CommandHandler, "CommandHandler" ) )
            break;
        sched_yield();
    }
}



bool plrsStateMachine::Call( void (plrsStateMachine::*callback)(), const char* name ){

    try{
        (this->*callback)();    // virtual: calls the module's implementation
        return true;
    }
    catch( const std::exception& e ){
        Print( string("exception in ")+name+": "+e.what()+"\n", ERR );
    }
    catch( ... ){
        Print( string("unknown exception in ")+name+"\n", ERR );
    }
    SetStatus( ERROR );
    return false;
}



void plrsStateMachine::Idle(){
    usleep(100000);
}

