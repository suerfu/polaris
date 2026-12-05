#include "plrsUserInput.h"

#include <iostream>
#include <mutex>
#include <queue>
#include <thread>


namespace {

std::mutex input_mutex;
std::queue<std::string> input_queue;


void ReadInput(){
    std::string tmp;
    while( std::cin >> tmp ){
        std::lock_guard<std::mutex> lock( input_mutex );
        input_queue.push( tmp );
    }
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
