// Unit test for ConfigParser.
// usage: testConfigParser <polaris source directory>
// Returns 0 if all checks pass.

#include "ConfigParser.h"
#include "plrsLogger.h"

#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using std::string;
using std::vector;

static int failures = 0;

#define CHECK( cond ) do{ \
    if( !(cond) ){ std::cerr << "FAIL line " << __LINE__ << ": " #cond << std::endl; ++failures; } \
}while(0)


int main( int argc, char* argv[] ){

    if( argc<2 ){
        std::cerr << "usage: " << argv[0] << " <polaris source dir>" << std::endl;
        return 1;
    }
    const string src = string( argv[1] ) + "/";
    const string test_toml = src + "exe/test/test.toml";

    // Expected errors below are printed; keep normal output quiet.
    plrsLogger::Instance().SetVerbosity( ERR );

    //------- basic types -------
    ConfigParser conf;
    CHECK( conf.LoadFile( test_toml )==0 );

    bool found = false;
    CHECK( conf.GetInt( "/param0", &found )==0 && found );
    CHECK( conf.GetIntArray( "/param1" )==vector<int>({1, 2, 3}) );
    CHECK( conf.GetInt( "/param1", -1 )==1 );     // first element of an array
    CHECK( conf.GetInt( "/dir1/param0", -1 )==4 );
    CHECK( conf.GetIntArray( "/dir1/param2" )==vector<int>({6, 7, 8, 9, 10}) );
    CHECK( conf.GetInt( "/dir1/param_int", -1 )==12 );
    CHECK( conf.GetBool( "/dir1/param_bool", false )==true );
    CHECK( conf.GetString( "/dir1/param_str" )=="hello world" );
    CHECK( std::fabs( conf.GetDouble( "/dir1/dir2/param_float", 0. )-0.0314 )<1e-12 );
    CHECK( std::fabs( conf.GetFloat( "/dir1/dir2/param_float", 0.f )-0.0314f )<1e-6 );
    CHECK( conf.GetInt( "/dir1/dir2/dir3/param1", -1 )==0 );
    CHECK( conf.GetInt( "/dir2/dir/subdir", -1 )==1 );
    CHECK( conf.GetString( "/dir1/param0" )=="4" );     // numbers can be read as strings

    //------- missing parameters and conversion errors -------
    CHECK( conf.GetString( "/nope" )=="" );
    CHECK( conf.GetString( "/nope", "def" )=="def" );
    CHECK( conf.GetInt( "/nope", 7 )==7 );
    conf.GetInt( "/nope", &found );
    CHECK( !found );
    conf.GetInt( "/dir1/param_str", &found );         // "hello world" is not an int
    CHECK( !found );
    conf.GetInt( "/dir1/dir2/param_float", &found );  // 0.0314 is not silently truncated
    CHECK( !found );
    CHECK( conf.GetStrArray( "/nope" ).empty() );

    //------- Find and directory listing -------
    CHECK( conf.Find( "/dir1/" ) );
    CHECK( conf.Find( "/dir1/dir2/param0" ) );
    CHECK( !conf.Find( "/dir1/nothing" ) );

    std::map< string, vector<string> > dirs = conf.GetListOfParameters( "/dir" );
    CHECK( dirs.size()==3 );
    CHECK( dirs.count( "/dir1/" ) && dirs.count( "/dir2/" ) && dirs.count( "/dir3/" ) );

    std::map< string, vector<string> > dir1 = conf.GetListOfParameters( "/dir1/param" );
    CHECK( dir1.count( "/dir1/param2" ) && dir1["/dir1/param2"].size()==5 );
    CHECK( !dir1.count( "/dir1/dir2/" ) );

    //------- flattened view -------
    {
        std::map< string, std::map< string, vector<string> > > all = conf.GetAllParameters();
        CHECK( all["/"]["param1"]==vector<string>({"1", "2", "3"}) );
        CHECK( all["/dir1/dir2/"]["param0"]==vector<string>({"4"}) );
        CHECK( all["/dir1/"].count( "param_bool" ) && !all["/dir1/"].count( "dir2" ) );
        CHECK( !all.count( "/dir1/dir2/dir3" ) && all.count( "/dir1/dir2/dir3/" ) );
    }

    //------- include -------
    CHECK( conf.GetInt( "/dir3/param12", -1 )==0 );           // including file takes precedence
    CHECK( conf.GetString( "/dir3/from_include" )=="yes" );
    CHECK( conf.GetDouble( "/dir3/sub/value", 0. )==1.5 );
    CHECK( !conf.Find( "/dir3/include" ) );
    CHECK( conf.GetConfigFileTxt().find( "from_include" )!=string::npos );

    //------- error handling leaves existing parameters intact -------
    CHECK( conf.LoadFile( src+"exe/test/does_not_exist.toml" )==-1 );
    CHECK( conf.LoadFile( src+"exe/test/test_bad.toml" )==-1 );
    CHECK( conf.LoadFile( src+"exe/test/test_recursive.toml" )==-1 );
    CHECK( conf.GetInt( "/dir1/param0", -1 )==4 );
    CHECK( !conf.Find( "/module" ) );

    //------- modify -------
    ConfigParser mod;
    CHECK( mod.AddParameter( "/a/b", "x" )==0 );
    CHECK( mod.AddParameter( "/a/b", "y" )==0 );
    CHECK( mod.GetStrArray( "/a/b" )==vector<string>({"x", "y"}) );
    CHECK( mod.AddParameter( "/a/b/c", "z" )==-1 );    // /a/b is a parameter, not a directory
    CHECK( mod.RemoveParameter( "/a/b", "x" )==0 );
    CHECK( mod.GetStrArray( "/a/b" )==vector<string>({"y"}) );
    CHECK( mod.RemoveParameter( "/a/b" )==0 );
    CHECK( !mod.Find( "/a/b" ) && mod.Find( "/a" ) );

    //------- copy and assignment -------
    ConfigParser copy( conf );
    CHECK( copy.ToString()==conf.ToString() );
    mod = conf;
    CHECK( mod.ToString()==conf.ToString() );
    CHECK( mod.GetInt( "/dir1/param_int", -1 )==12 );

    //------- serialization round trip -------
    std::stringstream ss;
    conf.Serialize( ss );
    ConfigParser back;
    CHECK( back.Deserialize( ss ) );
    CHECK( back.ToString()==conf.ToString() );
    CHECK( back.GetIntArray( "/dir1/param2" )==conf.GetIntArray( "/dir1/param2" ) );

    std::stringstream garbage( "not a config" );
    CHECK( !back.Deserialize( garbage ) );

    //------- legacy (pre-TOML) serialized configuration, as found in old raw data files -------
    {
        std::ifstream legacy( src+"exe/test/legacy_config.bin", std::ios::binary );
        ConfigParser old;
        CHECK( legacy.good() && old.Deserialize( legacy ) );
        CHECK( old.GetString( "/module/daq/fcn" )=="SaberDAQ" );
        CHECK( old.GetBool( "/module/daq/enable", false ) );
        CHECK( old.GetInt( "/module/daq/board0/channel0/threshold", -1 )==4000 );
        CHECK( old.GetString( "/module/daq/board0/channel0/label" )=="NaI anode" );   // quotes removed
        CHECK( old.GetDouble( "/module/daq/board0/pre_trigger_window_us", 0. )==1.5 );
        CHECK( static_cast<uint32_t>( old.GetInt( "/module/daq/board0/address", 0 ) )==0xEE000000u );
        CHECK( old.GetIntArray( "/values" )==vector<int>({1, 2, 3}) );
        CHECK( old.GetString( "/cmdl/comment" )=="legacy run" );
        CHECK( old.GetListOfParameters( "/module/daq/board" ).count( "/module/daq/board0/" ) );
    }

    //------- 32-bit values such as VME addresses -------
    {
        ConfigParser big;
        CHECK( big.LoadString( "addr = 0xEE000000\nmask = [0xFFFFFFFF, 1]\ntoo_big = 0x1FFFFFFFF\nneg = -5\n" )==0 );
        CHECK( static_cast<uint32_t>( big.GetInt( "/addr", 0 ) )==0xEE000000u );
        CHECK( static_cast<uint32_t>( big.GetIntArray( "/mask" )[0] )==0xFFFFFFFFu );
        CHECK( big.GetInt( "/too_big", 7 )==7 );
        CHECK( big.GetInt( "/neg", 0 )==-5 );
    }

    //------- commandline -------
    string demo1 = src + "demo1/demo1.toml";
    const char* args[] = { "polaris", "--cfg", demo1.c_str(), "--time", "10", "--foo", "a", "b",
                           "--flag", "--offset", "-5", "--key=value", "-t", "3" };
    int nargs = sizeof( args )/sizeof( args[0] );
    ConfigParser cmd;
    CHECK( cmd.LoadCmdl( nargs, const_cast<char**>( args ) )==0 );
    CHECK( cmd.GetInt( "/cmdl/time", -1 )==10 );
    CHECK( cmd.GetStrArray( "/cmdl/foo" )==vector<string>({"a", "b"}) );
    CHECK( cmd.GetBool( "/cmdl/flag", false ) );
    CHECK( cmd.GetString( "/cmdl/flag" )=="true" );
    CHECK( cmd.GetInt( "/cmdl/offset", 0 )==-5 );
    CHECK( cmd.GetString( "/cmdl/key" )=="value" );
    CHECK( cmd.GetInt( "/cmdl/t", -1 )==3 );
    CHECK( cmd.GetString( "/cmdl/cfg" )==demo1 );

    // the module list as plrsController::LoadModules sees it
    std::map< string, vector<string> > mdl = cmd.GetListOfParameters( "/module/" );
    CHECK( mdl.count( "/module/daq/" ) && mdl.count( "/module/recorder/" ) );
    CHECK( mdl.count( "/module/foo" ) && mdl["/module/foo"]==vector<string>({"bar"}) );
    CHECK( cmd.GetBool( "/module/daq/enable", false ) );
    CHECK( cmd.GetString( "/module/daq/lib" )=="./lib/librandom.so" );
    CHECK( cmd.GetFloat( "/module/daq/sample_interval", 0.f )==100000.f );

    // short-option aliases, as used by polaris
    const char* short_args[] = { "polaris", "-t", "5", "-h", "--cfg", demo1.c_str() };
    ConfigParser sh;
    CHECK( sh.LoadCmdl( 6, const_cast<char**>( short_args ), {{"t", "time"}, {"h", "help"}} )==0 );
    CHECK( sh.GetInt( "/cmdl/time", -1 )==5 );
    CHECK( sh.GetBool( "/cmdl/help", false ) );
    CHECK( !sh.Find( "/cmdl/t" ) && !sh.Find( "/cmdl/h" ) );

    const char* bad_args[] = { "polaris", "--cfg", "/no/such/file.toml" };
    ConfigParser bad;
    CHECK( bad.LoadCmdl( 3, const_cast<char**>( bad_args ) )==-1 );

    //------- every shipped config file parses -------
    const char* shipped[] = { "demo0/demo0.toml", "demo1/demo1.toml", "demo2/demo2.toml" };
    for( const char* f : shipped ){
        ConfigParser c;
        CHECK( c.LoadFile( src+f )==0 );
        CHECK( !c.GetListOfParameters( "/module/" ).empty() );
    }

    if( failures==0 )
        std::cout << "All ConfigParser tests passed" << std::endl;
    else
        std::cout << failures << " ConfigParser test(s) failed" << std::endl;
    return failures==0 ? 0 : 1;
}
