#include "plrsLogger.h"

#include <iomanip>
#include <iostream>


plrsLogger& plrsLogger::Instance(){
    static plrsLogger instance;     // thread-safe initialization since C++11
    return instance;
}


plrsLogger::plrsLogger() : verb( INFO ), last_print( 0 ){}


void plrsLogger::ConfigureFromArgs( int argc, char* argv[] ){
    for( int i=1; i<argc; i++){
        std::string arg( argv[i] );
        if( arg=="-v" || arg=="--verbose" || arg=="--detail" )
            SetVerbosity( DETAIL );
        else if( arg=="-q" || arg=="--quiet" )
            SetVerbosity( ERR );
        else if( arg=="-g" || arg=="--debug" )
            SetVerbosity( DEBUG );
        else if( arg=="--log" && i+1<argc ){
            if( !OpenLog( argv[i+1] ) )
                Print( "Error: cannot open log file "+std::string( argv[i+1] )+"\n", ERR );
        }
    }
}


void plrsLogger::SetVerbosity( VERBOSITY v ){
    std::lock_guard<std::mutex> lock( mtx );
    verb = v;
}


VERBOSITY plrsLogger::GetVerbosity() const{
    std::lock_guard<std::mutex> lock( mtx );
    return verb;
}


bool plrsLogger::OpenLog( const std::string& filename ){
    {
        std::lock_guard<std::mutex> lock( mtx );
        if( log.is_open() )
            log.close();
        log.open( filename.c_str(), std::ios::out );
        if( !log.is_open() )
            return false;
    }
    Print( "Creating log file "+filename+"\n", INFO );
    return true;
}


void plrsLogger::CloseLog(){
    std::lock_guard<std::mutex> lock( mtx );
    log.close();
}


static void print_timestamp( std::ostream& os, time_t ct ){
    tm tm_info;
    localtime_r( &ct, &tm_info );
    os << std::setfill('0') << std::setw(2) << tm_info.tm_hour << ":"
       << std::setfill('0') << std::setw(2) << tm_info.tm_min << ":"
       << std::setfill('0') << std::setw(2) << tm_info.tm_sec << "  "
       << std::setfill(' ') << std::setw(0);
}


static void print_space( std::ostream& os ){
    os << std::setw(10) << ' ' << std::setw(0);
}


void plrsLogger::Write( const std::string& msg, VERBOSITY v, bool logit ){

    std::lock_guard<std::mutex> lock( mtx );

    time_t ct = time(0);
    bool new_second = ( ct!=last_print );
    last_print = ct;

    if( new_second )
        print_timestamp( std::cout, ct );
    else
        print_space( std::cout );

    if( v==ERR )
        std::cout << "\033[1;31m" << msg << "\033[0m";
    else
        std::cout << msg;
    std::cout << std::flush;

    if( logit && log.is_open() ){
        if( new_second )
            print_timestamp( log, ct );
        else
            print_space( log );
        log << msg << std::flush;
    }
}
