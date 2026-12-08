#include <iostream>
#include <iomanip>
#include <cstring>
#include <map>
#include <dlfcn.h>

#include "ConfigParser.h"
#include "plrsLogger.h"
#include "plrsController.h"

#include "plrsBaseData.h"

using namespace std;

void PrintUsage( int argc, char* argv[], string libname = "" );

void PrintLogo();

int main( int argc, char* argv[] ){

    plrsLogger::Instance().ConfigureFromArgs( argc, argv );

    ConfigParser map;
    // short options documented in PrintUsage()
    const std::map<string, string> aliases = {
        {"t", "time"}, {"s", "set"}, {"h", "help"}, {"v", "verbose"}, {"q", "quiet"}, {"g", "debug"}
    };
    int cfg_status = map.LoadCmdl( argc, argv, aliases );

    if( map.GetString("/cmdl/version")!="" ){
        cout << plrsController::GetVersion() << endl;
        return 0;
    }

    bool help = map.Find("/cmdl/help");
    if( help || map.GetString("/cmdl/cfg")=="" ){

        string libname = map.GetString("/cmdl/help");
        
        if( libname=="" || libname=="true" )
            PrintUsage( argc, argv);
        else
            PrintUsage( argc, argv, libname);

        return help ? 0 : -1;
    }

    if( cfg_status<0 ){
        cerr << "Error: failed to load configuration file " << map.GetString("/cmdl/cfg")
             << " or to apply a --set override" << endl;
        return -1;
    }

    if( map.Find("/cmdl/verbose") || map.Find("/cmdl/detail") || map.Find("/cmdl/debug") ){
        map.Print();
    }

    plrsLogger::Instance().Print( "polaris " + plrsController::GetVersion() + "\n"
        "          If you use polaris in published work, please cite:\n"
        "          JINST 13 (2018) T12004, https://doi.org/10.1088/1748-0221/13/12/T12004\n"
        "          https://iopscience.iop.org/article/10.1088/1748-0221/13/12/T12004\n\n", INFO );

    int status = 0;
    {
        plrsController ctrl( &map );
        status = ctrl.StateLoop();      // 1 if the program stopped because of an error
    }                                   // modules are cleaned up here

    return status;
}

void PrintUsage( int argc, char* argv[], string libname ){

    cout << "usage: " << "polaris --cfg foo.toml [--option [parameter1...]]\n";
    
    cout << "\nRuns polaris DAQ program by loading the modules specified in the configuration file\n";
    
    cout << "\noptions:\n";
    
    cout << "    -h, --help\t\tshow this help message and exit. See below for optional parameter\n";
    
    cout << "    --help [libxxx.so]\tprints the commandline usage of polaris module in libxxx.so if defined\n";
    //cout << "\t\tUsers can specify custom commandline arguments as --xxx foo or -x for custom modules.\n"; 
    //cout << "\t\t-- is used for multi-characters while - is used for a single character.\n"; 
    //cout << "\t\tInside the framework, commandline arguments are accessed through ConfigParser with directory /cmdl/.\n";
    //cout << "\t\tThese custom commandline arguments are defined by each module/library to be used.\n"; 
    //cout << "\t\tIf defined, these parameters can be retrieved and printed to screen by specifying the library name after --help.\n\n";

    cout << "    --cfg [foo.toml]\tspecifies TOML configuration file\n";
    cout << "    -s, --set KEY=VALUE [KEY=VALUE...]\n";
    cout << "    \t\t\toverrides a parameter of the configuration file, e.g.\n";
    cout << "    \t\t\t--set module.daq.board0.address=0xEE000000 /module/daq/enable=false\n";
    cout << "    \t\t\tKEY is a TOML dotted key or a /path; VALUE is a TOML value\n";
    cout << "    \t\t\t(text that is not valid TOML is taken as a string). Repeatable.\n";
    cout << "    --version\t\tdisplays current polaris version\n";
    cout << "    -t, --time [second]\tspecifies maximum run time in seconds (time paused is not counted)\n";
    cout << "    --state-timeout [second]\n    \t\t\ttime allowed for every module to change state, e.g. to configure (default 30)\n";
    cout << "    --disable-input,--no-input\n    \t\t\tno user interaction; stop with -t or Ctrl+C\n";
    cout << "    \t\t\twith input (default), type q to stop or /module-name/command to send\n";
    cout << "    \t\t\ta command to the specific module\n";
    cout << "    \t\t\tCtrl+C (or kill) stops the run and closes files normally; a second Ctrl+C exits at once\n";
    
    cout << "    --log [foo.log]\tsame messages on the standard output is recorded in foo.log\n";
    cout << "    -q, --quiet\t\tonly errors will be printed\n";
    cout << "    -v, --verbose, --detail\n    \t\t\tprint messages with verbosity greater than DETAIL\n";
    cout << "    --debug\t\tprint all messages for debugging purposes\n";

    if( libname!="" ){

        cout << endl;

        void* handle;
        void (*PU)( void ); // function to print usage.

        handle = dlopen( libname.c_str(), RTLD_NOW);
        if( !handle ){
            cout << "Error: Unable to open "+libname+": "+dlerror() << "\n" << endl;
            return;
        }

        PU = reinterpret_cast< void (*)(void) >( dlsym( handle, "PrintUsage") );
        if( !PU ){
            cout << "Error: Unable to retrieve PrintUsage() from "+libname+": "+dlerror() << "\n" << endl;
        }
        else{
            PU();
        }
        dlclose( handle);
    }
}
