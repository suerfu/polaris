#ifndef PLRSBACKOFF_H
#define PLRSBACKOFF_H 1

#include <chrono>
#include <sched.h>
#include <thread>

//! Adaptive wait for polling loops: fast while data flows, nearly no CPU while idle.
//!
//! Call Wait() each time a poll finds nothing to do, and Reset() each time it finds work.
//! The first waits only yield the CPU (about the first 50 us, as fast as busy polling);
//! after that the thread sleeps 10 us, 20 us, 40 us, ... doubling up to max_us (1 ms by
//! default). A Reset() goes straight back to the fast phase.
//!
//! At high rates the poll always finds data, so the loop never sleeps. While idle it wakes
//! up about 1000 times per second (<1 % of a core) instead of spinning at 100 %.
//! An event arriving during a sleep waits at most max_us; keep max_us * (maximum event rate)
//! well below the number of buffers in circulation.
//!
//!     plrsBackoff idle;
//!     while( GetState()==RUN ){
//!         void* p = PullFromBuffer();
//!         if( p ){ Process( p ); idle.Reset(); }
//!         else   idle.Wait();
//!     }
class plrsBackoff{

public:

    explicit plrsBackoff( unsigned int max_us = 1000, unsigned int spins = 50, unsigned int min_us = 10 ) :
        max_us_( max_us ), spins_( spins ), min_us_( min_us ){
        Reset();
    }

    //! Nothing to do: yield or sleep, each time a little longer.
    void Wait(){
        if( count_ < spins_ ){
            ++count_;
            sched_yield();
            return;
        }
        std::this_thread::sleep_for( std::chrono::microseconds( sleep_us_ ) );
        sleep_us_ = ( sleep_us_*2 < max_us_ ) ? sleep_us_*2 : max_us_;
    }

    //! Work was found: go back to the fast (yield only) phase.
    void Reset(){
        count_ = 0;
        sleep_us_ = min_us_;
    }

private:

    unsigned int max_us_;   //!< longest sleep
    unsigned int spins_;    //!< number of yields before the first sleep
    unsigned int min_us_;   //!< first sleep

    unsigned int count_;
    unsigned int sleep_us_;
};

#endif
