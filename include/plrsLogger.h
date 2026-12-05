#ifndef PLRSLOGGER_H
#define PLRSLOGGER_H 1

#include <ctime>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>


//! Verbosity denotes the importance / detailness of each message.

//! The logger has a verbosity level configured during startup.
//! Each output message also has a verbosity level.
//! When the logger has a higher verbosity level than message's, the message is displayed.

enum VERBOSITY{ ERR = 1, INFO = 2, DETAIL = 3, DEBUG = 4};



//! plrsLogger is the process-wide, thread-safe message printer used by polaris.

//! Messages are printed to standard output with a time stamp (printed once per second),
//! and optionally mirrored to a log file.
//! Access the single instance with plrsLogger::Instance().

class plrsLogger {

public:

    static plrsLogger& Instance();
        //!< Returns the process-wide logger.

    void ConfigureFromArgs( int argc, char* argv[] );
        //!< Sets verbosity and log file from commandline flags:
        //!< -q/--quiet, -v/--verbose/--detail, -g/--debug and --log file.

    void SetVerbosity( VERBOSITY v );
        //!< Sets verbosity of entire program.

    VERBOSITY GetVerbosity() const;
        //!< Returns the current verbosity.

    bool OpenLog( const std::string& filename );
        //!< Mirror output to the given log file. Returns false if the file cannot be opened.

    void CloseLog();
        //!< Stop mirroring output to the log file.

    template < class T >
    void Print( const T& t, VERBOSITY v, bool logit = true ){
        //!< Print message t with verbosity v. If logit is false, the message is not written to the log file.
        if( v > GetVerbosity() )
            return;
        std::ostringstream ss;
        ss << t;
        Write( ss.str(), v, logit );
    }

private:

    plrsLogger();
    plrsLogger( const plrsLogger& ) = delete;
    plrsLogger& operator=( const plrsLogger& ) = delete;

    void Write( const std::string& msg, VERBOSITY v, bool logit );

    mutable std::mutex mtx;
        //!< Protects output streams and member variables.

    VERBOSITY verb;
        //!< Verbosity of the program execution.

    std::ofstream log;
        //!< Optional output log file, enabled via --log foo.log.

    time_t last_print;
        //!< Time of last output. Used to prevent putting time stamp on every message.
};

#endif
