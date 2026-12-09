#include "plrsUserInput.h"

#include <cerrno>
#include <mutex>
#include <queue>
#include <thread>

#include <poll.h>
#include <unistd.h>


namespace {

std::mutex input_mutex;
std::queue<std::string> input_queue;


void Push( std::string& line ){
    size_t a = line.find_first_not_of( " \t\r" );
    size_t b = line.find_last_not_of( " \t\r" );
    if( a!=std::string::npos ){
        std::lock_guard<std::mutex> lock( input_mutex );
        input_queue.push( line.substr( a, b-a+1 ) );
    }
    line.clear();
}


// Reads standard input with poll()/read() on file descriptor 0 and splits it into lines, so
// that a command can have arguments: "/module/command arg1 arg2" is one command.
// std::cin is not used: a thread blocked in std::cin holds the lock of stdin, and exit()
// then waits for that lock, so the program would not end until another key was pressed.
void ReadInput(){
    std::string line;
    char buf[256];
    while( true ){
        pollfd pfd = { STDIN_FILENO, POLLIN, 0 };
        int r = poll( &pfd, 1, 200 );
        if( r<0 && errno==EINTR )
            continue;
        if( r<0 )
            break;
        if( r==0 )
            continue;

        ssize_t n = read( STDIN_FILENO, buf, sizeof(buf) );
        if( n<0 && ( errno==EINTR || errno==EAGAIN ) )
            continue;
        if( n<=0 )
            break;      // end of input (Ctrl+D) or error

        for( ssize_t i=0; i<n; ++i ){
            if( buf[i]=='\n' )
                Push( line );
            else
                line += buf[i];
        }
    }
    Push( line );
}

}


std::string getstr(){
    static std::once_flag started;
    std::call_once( started, [](){ std::thread( ReadInput ).detach(); } );

    std::lock_guard<std::mutex> lock( input_mutex );
    if( input_queue.empty() )
        return "";
    std::string ret = input_queue.front();
    input_queue.pop();
    return ret;
}
