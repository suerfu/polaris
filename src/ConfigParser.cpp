#include "ConfigParser.h"
#include "plrsLogger.h"

#include <toml.hpp>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <mutex>
#include <sstream>
#include <stdexcept>

#include <climits>
#include <unistd.h>


namespace {

typedef toml::ordered_value value_t;
typedef toml::ordered_table table_t;
typedef toml::ordered_array array_t;

typedef std::vector<std::string> keys_t;


void Log( const std::string& msg, VERBOSITY v ){
    plrsLogger::Instance().Print( "ConfigParser : "+msg+"\n", v );
}


//------- path handling -------------------------------------------------------

//! Splits "/a/b/c" into {"a","b","c"}. Empty components are ignored.
keys_t SplitPath( const std::string& path ){
    keys_t keys;
    std::string cur;
    for( char c : path ){
        if( c=='/' ){
            if( !cur.empty() ) keys.push_back( cur );
            cur.clear();
        }
        else
            cur += c;
    }
    if( !cur.empty() ) keys.push_back( cur );
    return keys;
}


//! Joins {"a","b"} into "/a/b/". Root is "/".
std::string JoinDir( const keys_t& keys ){
    std::string s = "/";
    for( const std::string& k : keys )
        s += k + "/";
    return s;
}


std::string JoinPath( const keys_t& keys ){
    std::string s;
    for( const std::string& k : keys )
        s += "/" + k;
    return s.empty() ? "/" : s;
}


const value_t* Lookup( const value_t& root, const keys_t& keys ){
    const value_t* cur = &root;
    for( const std::string& k : keys ){
        if( !cur->is_table() )
            return nullptr;
        const table_t& t = cur->as_table();
        table_t::const_iterator it = t.find( k );
        if( it==t.end() )
            return nullptr;
        cur = &it->second;
    }
    return cur;
}


//! Returns the table at keys, creating tables as needed. Throws if a non-table is in the way.
value_t& GetOrCreateTable( value_t& root, const keys_t& keys ){
    value_t* cur = &root;
    for( const std::string& k : keys ){
        table_t& t = cur->as_table();
        if( !t.contains( k ) )
            t.emplace( k, value_t( table_t() ) );
        cur = &t.at( k );
        if( !cur->is_table() )
            throw std::runtime_error( k+" is a parameter, not a directory" );
    }
    return *cur;
}


//------- type conversion -----------------------------------------------------

std::string Lower( std::string s ){
    for( char& c : s ) c = static_cast<char>( std::tolower( static_cast<unsigned char>(c) ) );
    return s;
}


bool ToStr( const value_t& v, std::string& out ){
    switch( v.type() ){
        case toml::value_t::string   : out = v.as_string(); return true;
        case toml::value_t::integer  : out = std::to_string( v.as_integer() ); return true;
        case toml::value_t::boolean  : out = v.as_boolean() ? "true" : "false"; return true;
        case toml::value_t::floating :
        case toml::value_t::offset_datetime :
        case toml::value_t::local_datetime :
        case toml::value_t::local_date :
        case toml::value_t::local_time : out = toml::format( v ); return true;
        default : return false;
    }
}


//! Parses an integer from a string using TOML conventions: decimal, or 0x / 0o / 0b prefixes.
bool StrToInt( const std::string& s0, long long& out ){
    std::string s = s0;
    s.erase( std::remove( s.begin(), s.end(), '_' ), s.end() );
    if( s.empty() ) return false;

    size_t pos = ( s[0]=='+' || s[0]=='-' ) ? 1 : 0;
    int base = 10;
    if( s.size()>pos+2 && s[pos]=='0' ){
        char p = static_cast<char>( std::tolower( s[pos+1] ) );
        if( p=='x' ) base = 16;
        else if( p=='o' ) base = 8;
        else if( p=='b' ) base = 2;
        if( base!=10 ) s.erase( pos, 2 );
    }

    errno = 0;
    char* end = nullptr;
    long long r = std::strtoll( s.c_str(), &end, base );
    if( errno!=0 || end==s.c_str() || *end!='\0' )
        return false;
    out = r;
    return true;
}


bool StrToDouble( const std::string& s0, double& out ){
    std::string s = s0;
    s.erase( std::remove( s.begin(), s.end(), '_' ), s.end() );
    if( s.empty() ) return false;
    errno = 0;
    char* end = nullptr;
    double r = std::strtod( s.c_str(), &end );
    if( errno==ERANGE || end==s.c_str() || *end!='\0' )
        return false;
    out = r;
    return true;
}


bool ToInt( const value_t& v, long long& out ){
    switch( v.type() ){
        case toml::value_t::integer : out = v.as_integer(); return true;
        case toml::value_t::floating : {
            double d = v.as_floating();
            if( d!=static_cast<double>( static_cast<long long>(d) ) )
                return false;   // refuse to silently truncate 3.5 to 3
            out = static_cast<long long>(d);
            return true;
        }
        case toml::value_t::string : return StrToInt( v.as_string(), out );
        default : return false;
    }
}


//! Integer that fits in 32 bits. Values from 0x80000000 to 0xFFFFFFFF (register addresses, masks)
//! are returned with the same bit pattern as a negative int, as the old parser did.
bool ToInt32( const value_t& v, long long& out ){
    long long r = 0;
    if( !ToInt( v, r ) )
        return false;
    if( r<std::numeric_limits<int32_t>::min() || r>static_cast<long long>( std::numeric_limits<uint32_t>::max() ) )
        return false;
    out = static_cast<int32_t>( static_cast<uint32_t>( r ) );
    return true;
}


bool ToDouble( const value_t& v, double& out ){
    switch( v.type() ){
        case toml::value_t::floating : out = v.as_floating(); return true;
        case toml::value_t::integer : out = static_cast<double>( v.as_integer() ); return true;
        case toml::value_t::string : return StrToDouble( v.as_string(), out );
        default : return false;
    }
}


bool ToBool( const value_t& v, bool& out ){
    switch( v.type() ){
        case toml::value_t::boolean : out = v.as_boolean(); return true;
        case toml::value_t::integer : out = v.as_integer()!=0; return true;
        case toml::value_t::string : {
            std::string s = Lower( v.as_string() );
            if( s=="true" || s=="yes" || s=="on" || s=="1" ){ out = true; return true; }
            if( s=="false" || s=="no" || s=="off" || s=="0" ){ out = false; return true; }
            return false;
        }
        default : return false;
    }
}


std::string Describe( const value_t& v ){
    std::string s;
    if( ToStr( v, s ) ) return "'"+s+"'";
    return v.is_table() ? "a directory" : "an array";
}


//! Converts value v (or each element if v is an array) with conv. Unconvertible elements are reported and skipped.
template < class T, class R >
std::vector<T> ConvertArray( const value_t* v, const std::string& name, const char* type,
                             bool (*conv)( const value_t&, R& ) ){
    std::vector<T> ret;
    if( v==nullptr || v->is_table() )
        return ret;

    std::vector<const value_t*> elems;
    if( v->is_array() )
        for( const value_t& e : v->as_array() ) elems.push_back( &e );
    else
        elems.push_back( v );

    for( const value_t* e : elems ){
        R r;
        if( conv( *e, r ) )
            ret.push_back( static_cast<T>( r ) );
        else
            Log( "Error: element "+Describe( *e )+" of "+name+" is not a valid "+type, ERR );
    }
    return ret;
}


//! Returns the scalar at name (first element if it is an array), or nullptr.
const value_t* Scalar( const value_t* v ){
    if( v==nullptr || v->is_table() )
        return nullptr;
    if( v->is_array() )
        return v->as_array().empty() ? nullptr : &v->as_array().front();
    return v;
}


//------- merging and loading -------------------------------------------------

//! Recursively merges src into dst. Values in src override values in dst, except that tables are merged.
void Merge( value_t& dst, const value_t& src, const std::string& path ){
    table_t& d = dst.as_table();
    for( const auto& kv : src.as_table() ){
        table_t::iterator it = d.find( kv.first );
        if( it!=d.end() && it->second.is_table() && kv.second.is_table() )
            Merge( it->second, kv.second, path+kv.first+"/" );
        else{
            if( it!=d.end() )
                Log( "Parameter "+path+kv.first+" is redefined", DETAIL );
            d[ kv.first ] = kv.second;
        }
    }
}


std::string DirName( const std::string& path ){
    size_t pos = path.rfind( '/' );
    return pos==std::string::npos ? "" : path.substr( 0, pos+1 );
}


std::string Canonical( const std::string& path ){
    char buf[PATH_MAX];
    return realpath( path.c_str(), buf ) ? std::string( buf ) : path;
}


std::string ReadFile( const std::string& filename ){
    std::ifstream file( filename.c_str() );
    if( !file.is_open() )
        throw std::runtime_error( "cannot open file "+filename );
    std::stringstream buffer;
    buffer << file.rdbuf();
    return buffer.str();
}


//! Makes every float print in its shortest exact decimal form (e.g. 3.14e-2 prints as 0.0314).
//! toml11 keeps the written style of scientific floats with an off-by-one precision,
//! so without this the text would grow by one digit on every format/parse round trip.
void NormalizeFloats( value_t& v ){
    if( v.is_table() ){
        for( auto& kv : v.as_table() ) NormalizeFloats( kv.second );
    }
    else if( v.is_array() ){
        for( value_t& e : v.as_array() ) NormalizeFloats( e );
    }
    else if( v.is_floating() ){
        double d = v.as_floating();
        toml::floating_format_info& fmt = v.as_floating_fmt( std::nothrow );
        fmt.fmt = toml::floating_format::defaultfloat;
        fmt.prec = std::numeric_limits<double>::max_digits10;
        for( int p=1; p<std::numeric_limits<double>::max_digits10; ++p ){
            std::ostringstream ss;
            ss.precision( p );
            ss << d;
            if( std::strtod( ss.str().c_str(), nullptr )==d ){
                fmt.prec = static_cast<std::size_t>( p );
                break;
            }
        }
    }
}


//! Parses TOML text; name is used in error messages. Throws toml::syntax_error on failure.
value_t ParseText( const std::string& text, const std::string& name ){
    std::istringstream is( text );
    value_t v = toml::parse<toml::ordered_type_config>( is, name );
    NormalizeFloats( v );
    return v;
}


const char* const INCLUDE_KEY = "include";


//! Replaces every `include = "file"` (or array of files) in tbl and its sub-tables
//! with the contents of those files. Keys written next to the include override the included ones.
void ResolveIncludes( value_t& tbl, const std::string& base_dir, keys_t& stack, std::string& raw_text );


value_t ParseFileWithIncludes( const std::string& filename, keys_t& stack, std::string& raw_text ){
    std::string canon = Canonical( filename );
    if( std::find( stack.begin(), stack.end(), canon )!=stack.end() )
        throw std::runtime_error( "recursive include of "+filename );

    std::string text = ReadFile( filename );
    value_t v = ParseText( text, filename );

    if( !raw_text.empty() )
        raw_text += "\n# ===== " + filename + " =====\n";
    raw_text += text;

    stack.push_back( canon );
    ResolveIncludes( v, DirName( filename ), stack, raw_text );
    stack.pop_back();
    return v;
}


void ResolveIncludes( value_t& tbl, const std::string& base_dir, keys_t& stack, std::string& raw_text ){
    if( !tbl.is_table() )
        return;

    for( auto& kv : tbl.as_table() )
        if( kv.first!=INCLUDE_KEY )
            ResolveIncludes( kv.second, base_dir, stack, raw_text );

    table_t& t = tbl.as_table();
    if( !t.contains( INCLUDE_KEY ) )
        return;

    keys_t files;
    const value_t& inc = t.at( INCLUDE_KEY );
    if( inc.is_string() )
        files.push_back( inc.as_string() );
    else if( inc.is_array() ){
        for( const value_t& e : inc.as_array() ){
            if( !e.is_string() )
                throw std::runtime_error( "include must be a file name or an array of file names" );
            files.push_back( e.as_string() );
        }
    }
    else
        throw std::runtime_error( "include must be a file name or an array of file names" );
    t.erase( INCLUDE_KEY );

    value_t merged( (table_t()) );
    for( const std::string& f : files ){
        std::string path = ( !f.empty() && f[0]=='/' ) ? f : base_dir + f;
        Log( "Including "+path, DEBUG );
        Merge( merged, ParseFileWithIncludes( path, stack, raw_text ), "/" );
    }
    Merge( merged, tbl, "/" );
    tbl = merged;
}


//------- serialization -------------------------------------------------------

const uint32_t SERIAL_HEADER = 0xcc1234cc;
const uint32_t SERIAL_VERSION = 1;  // version 1: header, version, length, TOML text, header

}   // anonymous namespace



struct ConfigParser::Impl {
    mutable std::recursive_mutex mtx;
    value_t root;
    std::string raw_text;

    Impl() : root( table_t() ){}

    //! Appends value at path keys. An existing scalar becomes an array.
    void Add( const keys_t& keys, const value_t& v ){
        if( keys.empty() )
            throw std::runtime_error( "empty parameter name" );
        value_t& parent = GetOrCreateTable( root, keys_t( keys.begin(), keys.end()-1 ) );
        table_t& t = parent.as_table();
        const std::string& key = keys.back();

        if( !t.contains( key ) ){
            t.emplace( key, v );
            return;
        }
        value_t& cur = t.at( key );
        if( cur.is_table() )
            throw std::runtime_error( JoinPath( keys )+" is a directory" );
        if( !cur.is_array() ){
            array_t a;
            a.push_back( cur );
            cur = value_t( a );
        }
        cur.as_array().push_back( v );
    }
};



ConfigParser::ConfigParser() : impl( new Impl ){}


ConfigParser::ConfigParser( const char* filename ) : impl( new Impl ){
    LoadFile( filename );
}


ConfigParser::ConfigParser( int argc, char* argv[] ) : impl( new Impl ){
    LoadCmdl( argc, argv );
}


ConfigParser::~ConfigParser(){}


ConfigParser::ConfigParser( const ConfigParser& rhs ) : impl( new Impl ){
    std::lock_guard<std::recursive_mutex> lock( rhs.impl->mtx );
    impl->root = rhs.impl->root;
    impl->raw_text = rhs.impl->raw_text;
}


ConfigParser& ConfigParser::operator=( const ConfigParser& rhs ){
    if( this==&rhs )
        return *this;
    value_t root;
    std::string raw;
    {
        std::lock_guard<std::recursive_mutex> lock( rhs.impl->mtx );
        root = rhs.impl->root;
        raw = rhs.impl->raw_text;
    }
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    impl->root = root;
    impl->raw_text = raw;
    return *this;
}



//======= Operations on entire structure ======================================

//------- commandline overrides -----------------------------------------------

namespace {

std::string Trim( const std::string& s ){
    size_t a = s.find_first_not_of( " \t" );
    if( a==std::string::npos ) return "";
    size_t b = s.find_last_not_of( " \t" );
    return s.substr( a, b-a+1 );
}


//! Path of an override key: "/a/b/c" or a TOML dotted key 'a."b*".c'. Throws on syntax errors.
keys_t OverrideKey( const std::string& key ){
    if( key.empty() )
        throw std::runtime_error( "empty parameter name" );
    if( key[0]=='/' ){
        keys_t keys = SplitPath( key );
        if( keys.empty() )
            throw std::runtime_error( "empty parameter name" );
        return keys;
    }
    // Let the TOML parser handle quoting and dots: "key = 0" becomes nested one-entry tables.
    value_t v = ParseText( key+" = 0", "key" );
    keys_t keys;
    const value_t* cur = &v;
    while( cur->is_table() ){
        if( cur->as_table().size()!=1 )
            throw std::runtime_error( "invalid parameter name" );
        keys.push_back( cur->as_table().begin()->first );
        cur = &cur->as_table().begin()->second;
    }
    return keys;
}


//! Value of an override: a TOML value, or the text itself as a string.
value_t OverrideValue( const std::string& text ){
    try{
        value_t v = ParseText( "v = "+text, "value" );
        if( v.as_table().size()==1 && v.as_table().contains( "v" ) )
            return v.as_table().at( "v" );
    }
    catch( const std::exception& ){}
    return value_t( text );
}


//! Quotes a key for TOML text if it is not a bare key.
std::string TomlKey( const std::string& k ){
    bool bare = !k.empty() && std::all_of( k.begin(), k.end(), []( char c ){
        return std::isalnum( static_cast<unsigned char>(c) ) || c=='_' || c=='-';
    } );
    return bare ? k : toml::format( value_t( k ) );
}

}   // namespace


int ConfigParser::Override( const std::string& assignment ){
    size_t eq = assignment.find( '=' );
    if( eq==std::string::npos ){
        Log( "Error: override '"+assignment+"' must have the form KEY=VALUE", ERR );
        return -1;
    }
    std::string key_text = Trim( assignment.substr( 0, eq ) );
    std::string value_text = Trim( assignment.substr( eq+1 ) );

    keys_t keys;
    try{
        keys = OverrideKey( key_text );
    }
    catch( const std::exception& ){
        Log( "Error: invalid parameter name '"+key_text+"' in override '"+assignment+"'", ERR );
        return -1;
    }
    value_t value = OverrideValue( value_text );
    const std::string path = JoinPath( keys );

    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    const value_t* prev = Lookup( impl->root, keys );
    if( prev!=nullptr && prev->is_table() && !value.is_table() ){
        Log( "Error: cannot override "+path+" with a value: it is a directory", ERR );
        return -1;
    }
    for( size_t i=1; i<keys.size(); ++i ){
        const value_t* p = Lookup( impl->root, keys_t( keys.begin(), keys.begin()+i ) );
        if( p!=nullptr && !p->is_table() ){
            Log( "Error: cannot override "+path+": "+JoinPath( keys_t( keys.begin(), keys.begin()+i ) )
                 +" is a parameter, not a directory", ERR );
            return -1;
        }
    }

    // Build {k0 = {k1 = ... {kn = value}}} and merge it, so that an inline table merges into a table.
    value_t wrapper( value );
    for( keys_t::const_reverse_iterator k = keys.rbegin(); k!=keys.rend(); ++k ){
        value_t t( (table_t()) );
        t.as_table().emplace( *k, wrapper );
        wrapper = t;
    }
    Merge( impl->root, wrapper, "/" );

    std::string formatted;
    for( size_t i=0; i<keys.size(); ++i )
        formatted += ( i ? "." : "" ) + TomlKey( keys[i] );
    formatted += " = " + toml::format( value );

    if( prev==nullptr && !( keys.size()>0 && keys[0]=="cmdl" ) )
        Log( "Warning: override of "+path+", which is not in the configuration (check the spelling)", INFO );
    Log( "Override: "+formatted, DETAIL );

    if( impl->raw_text.find( "# ===== commandline overrides =====" )==std::string::npos )
        impl->raw_text += "\n# ===== commandline overrides =====\n";
    impl->raw_text += "# " + formatted + "\n";
    return 0;
}


int ConfigParser::LoadCmdl( int argc, char* argv[], const std::map<std::string, std::string>& aliases ){

    Log( "Loading commandline arguments...", DEBUG );

    value_t cmdl( (table_t()) );
    keys_t cfg_files;
    keys_t overrides;
    bool missing_set_value = false;

    // A token is an option name if it starts with '-' and is not a negative number.
    auto is_key = []( const char* s ){
        return s[0]=='-' && s[1]!='\0' && !std::isdigit( static_cast<unsigned char>( s[1] ) ) && s[1]!='.';
    };

    for( int i=1; i<argc; ){
        std::string key( argv[i++] );
        key.erase( 0, key.find_first_not_of( '-' ) );

        keys_t values;
        size_t eq = key.find( '=' );
        if( eq!=std::string::npos ){     // --key=value
            values.push_back( key.substr( eq+1 ) );
            key = key.substr( 0, eq );
        }
        while( i<argc && !is_key( argv[i] ) )
            values.push_back( argv[i++] );

        if( key.empty() )
            continue;

        std::map<std::string, std::string>::const_iterator alias = aliases.find( key );
        if( alias!=aliases.end() )
            key = alias->second;

        table_t& t = cmdl.as_table();
        if( values.empty() ){
            if( !t.contains( key ) ) t.emplace( key, value_t( true ) );
        }
        else if( values.size()==1 && !t.contains( key ) )
            t.emplace( key, value_t( values[0] ) );
        else{
            array_t a;
            if( t.contains( key ) ){
                const value_t& prev = t.at( key );
                if( prev.is_array() ) a = prev.as_array();
                else a.push_back( prev );
            }
            for( const std::string& v : values ) a.push_back( value_t( v ) );
            t[ key ] = value_t( a );
        }
        Log( "Commandline parameter /cmdl/"+key+( values.empty() ? "" : " : "+values.back() ), DEBUG );

        if( key=="cfg" || key=="config" )
            cfg_files.insert( cfg_files.end(), values.begin(), values.end() );
        else if( key=="set" ){
            if( values.empty() ){
                Log( "Error: --set needs KEY=VALUE", ERR );
                missing_set_value = true;
            }
            overrides.insert( overrides.end(), values.begin(), values.end() );
        }
    }

    int ret = 0;
    for( const std::string& f : cfg_files )
        if( LoadFile( f )<0 )
            ret = -1;

    {
        // Merge commandline last so that it takes precedence over a [cmdl] table in a config file.
        std::lock_guard<std::recursive_mutex> lock( impl->mtx );
        value_t wrapper( (table_t()) );
        wrapper.as_table().emplace( "cmdl", cmdl );
        Merge( impl->root, wrapper, "/" );
    }

    // --set KEY=VALUE overrides the configuration files, in commandline order.
    for( const std::string& a : overrides )
        if( Override( a )<0 )
            ret = -1;
    if( missing_set_value )
        ret = -1;
    return ret;
}


int ConfigParser::LoadFile( const std::string& filename ){
    Log( "Loading configuration file "+filename, DEBUG );
    try{
        keys_t stack;
        std::string raw;
        value_t v = ParseFileWithIncludes( filename, stack, raw );

        std::lock_guard<std::recursive_mutex> lock( impl->mtx );
        Merge( impl->root, v, "/" );
        if( !impl->raw_text.empty() )
            impl->raw_text += "\n# ===== " + filename + " =====\n";
        impl->raw_text += raw;
    }
    catch( const std::exception& e ){
        Log( "Error loading "+filename+":\n"+e.what(), ERR );
        return -1;
    }
    return 0;
}


int ConfigParser::LoadString( const std::string& text, const std::string& name ){
    try{
        value_t v = ParseText( text, name );
        keys_t stack;
        std::string raw;
        ResolveIncludes( v, "", stack, raw );

        std::lock_guard<std::recursive_mutex> lock( impl->mtx );
        Merge( impl->root, v, "/" );
    }
    catch( const std::exception& e ){
        Log( "Error parsing "+name+":\n"+e.what(), ERR );
        return -1;
    }
    return 0;
}


void ConfigParser::Clear(){
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    impl->root = value_t( table_t() );
    impl->raw_text.clear();
}


std::string ConfigParser::GetConfigFileTxt() const{
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    return impl->raw_text;
}


std::string ConfigParser::ToString() const{
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    if( impl->root.as_table().empty() )
        return "";
    return toml::format( impl->root );
}


void ConfigParser::Serialize( std::ostream& os ) const{
    std::string text = ToString();
    uint32_t len = static_cast<uint32_t>( text.size() );
    os.write( reinterpret_cast<const char*>( &SERIAL_HEADER ), sizeof( SERIAL_HEADER ) );
    os.write( reinterpret_cast<const char*>( &SERIAL_VERSION ), sizeof( SERIAL_VERSION ) );
    os.write( reinterpret_cast<const char*>( &len ), sizeof( len ) );
    os.write( text.data(), len );
    os.write( reinterpret_cast<const char*>( &SERIAL_HEADER ), sizeof( SERIAL_HEADER ) );
}


//! Reads the binary format written by polaris before the TOML parser, so that configurations
//! embedded in old raw data files can still be read. Layout:
//!   header, uint32 total bytes (including both headers), uint32 version (0),
//!   per directory: string name, uint32 nb of parameters,
//!     per parameter: string name, uint32 nb of values, values as strings,
//!   header.
//! Every string is a uint32 length followed by its characters.
//! Values are imported as strings (or arrays of strings), exactly as the old parser stored them;
//! the getters convert them as needed.
bool ConfigParser::DeserializeLegacy( std::istream& is, uint32_t total_bytes ){

    uint32_t bytes_read = 3*sizeof( uint32_t );    // header, size, version already read
    bool ok = true;

    auto read_u32 = [&]( uint32_t& v ){
        is.read( reinterpret_cast<char*>( &v ), sizeof( v ) );
        bytes_read += sizeof( v );
        ok = ok && static_cast<bool>( is );
    };
    auto read_str = [&]( std::string& out ){
        uint32_t len = 0;
        read_u32( len );
        if( !ok || len>total_bytes ){ ok = false; return; }
        out.assign( len, '\0' );
        if( len>0 ) is.read( &out[0], len );
        bytes_read += len;
        ok = ok && static_cast<bool>( is );
    };
    auto strip_quotes = []( std::string v ){
        if( v.size()>=2 && v.front()=='"' && v.back()=='"' )
            v = v.substr( 1, v.size()-2 );
        return v;
    };

    Impl tmp;
    try{
        while( ok && bytes_read+sizeof( uint32_t )<total_bytes ){
            std::string dir;
            uint32_t nparam = 0;
            read_str( dir );
            read_u32( nparam );
            for( uint32_t i=0; ok && i<nparam; i++ ){
                std::string param;
                uint32_t nval = 0;
                read_str( param );
                read_u32( nval );
                keys_t keys = SplitPath( dir+"/"+param );
                for( uint32_t j=0; ok && j<nval; j++ ){
                    std::string val;
                    read_str( val );
                    if( ok && !keys.empty() )
                        tmp.Add( keys, value_t( strip_quotes( val ) ) );
                }
            }
        }
    }
    catch( const std::exception& e ){
        Log( std::string( "Error: invalid legacy serialized configuration: " )+e.what(), ERR );
        return false;
    }

    uint32_t trailer = 0;
    read_u32( trailer );
    if( !ok || trailer!=SERIAL_HEADER ){
        Log( "Error: legacy serialized configuration is truncated or corrupt", ERR );
        return false;
    }

    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    impl->root = tmp.root;
    impl->raw_text.clear();
    return true;
}


bool ConfigParser::Deserialize( std::istream& is ){
    uint32_t header = 0, second = 0, len = 0, trailer = 0;

    is.read( reinterpret_cast<char*>( &header ), sizeof( header ) );
    if( !is || header!=SERIAL_HEADER ){
        Log( "Error: stream does not contain a serialized configuration (or has different endianness)", ERR );
        return false;
    }

    // Current format: header, version (1), length, text, header.
    // Legacy format:  header, total bytes, version (0), ...  (total bytes is always > 1)
    is.read( reinterpret_cast<char*>( &second ), sizeof( second ) );
    if( !is ){
        Log( "Error: serialized configuration is truncated", ERR );
        return false;
    }
    if( second!=SERIAL_VERSION ){
        uint32_t version = 0;
        is.read( reinterpret_cast<char*>( &version ), sizeof( version ) );
        if( is && version==0 )
            return DeserializeLegacy( is, second );
        Log( "Error: unsupported serialized configuration version", ERR );
        return false;
    }

    is.read( reinterpret_cast<char*>( &len ), sizeof( len ) );
    std::string text( len, '\0' );
    if( len>0 )
        is.read( &text[0], len );
    is.read( reinterpret_cast<char*>( &trailer ), sizeof( trailer ) );
    if( !is || trailer!=SERIAL_HEADER ){
        Log( "Error: serialized configuration is truncated", ERR );
        return false;
    }

    ConfigParser tmp;
    if( tmp.LoadString( text, "serialized configuration" )<0 )
        return false;

    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    impl->root = tmp.impl->root;
    impl->raw_text = text;
    return true;
}



//======= Operation on individual parameters ==============================

int ConfigParser::AddParameter( const std::string& name, const std::string& value ){
    try{
        std::lock_guard<std::recursive_mutex> lock( impl->mtx );
        impl->Add( SplitPath( name ), value_t( value ) );
    }
    catch( const std::exception& e ){
        Log( "Error: cannot add "+name+": "+e.what(), ERR );
        return -1;
    }
    return 0;
}


int ConfigParser::RemoveParameter( const std::string& name ){
    keys_t keys = SplitPath( name );
    if( keys.empty() )
        return -1;
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    value_t* parent = const_cast<value_t*>( Lookup( impl->root, keys_t( keys.begin(), keys.end()-1 ) ) );
    if( parent==nullptr || !parent->is_table() )
        return -1;
    return parent->as_table().erase( keys.back() )>0 ? 0 : -1;
}


int ConfigParser::RemoveParameter( const std::string& name, const std::string& value ){
    keys_t keys = SplitPath( name );
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    value_t* v = const_cast<value_t*>( Lookup( impl->root, keys ) );
    if( v==nullptr || v->is_table() )
        return -1;

    auto matches = [&value]( const value_t& e ){
        std::string s;
        return ToStr( e, s ) && s==value;
    };

    if( v->is_array() ){
        array_t& a = v->as_array();
        a.erase( std::remove_if( a.begin(), a.end(), matches ), a.end() );
        if( !a.empty() )
            return 0;
    }
    else if( !matches( *v ) )
        return 0;
    return RemoveParameter( name );
}


bool ConfigParser::Find( const std::string& name ) const{
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    return Lookup( impl->root, SplitPath( name ) )!=nullptr;
}


std::vector<std::string> ConfigParser::GetStrArray( const std::string& name ) const{
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    return ConvertArray<std::string, std::string>( Lookup( impl->root, SplitPath( name ) ), name, "string", ToStr );
}


std::vector<int> ConfigParser::GetIntArray( const std::string& name ) const{
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    return ConvertArray<int, long long>( Lookup( impl->root, SplitPath( name ) ), name, "32-bit integer", ToInt32 );
}


std::vector<float> ConfigParser::GetFloatArray( const std::string& name ) const{
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    return ConvertArray<float, double>( Lookup( impl->root, SplitPath( name ) ), name, "number", ToDouble );
}


std::vector<double> ConfigParser::GetDoubleArray( const std::string& name ) const{
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    return ConvertArray<double, double>( Lookup( impl->root, SplitPath( name ) ), name, "number", ToDouble );
}


std::vector<bool> ConfigParser::GetBoolArray( const std::string& name ) const{
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    return ConvertArray<bool, bool>( Lookup( impl->root, SplitPath( name ) ), name, "boolean", ToBool );
}


std::string ConfigParser::GetString( const std::string& name ) const{
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    std::string s;
    const value_t* v = Scalar( Lookup( impl->root, SplitPath( name ) ) );
    if( v!=nullptr )
        ToStr( *v, s );
    return s;
}


namespace {

// Removes comments and puts arrays and inline tables on one line, recursively.
void OneLine( value_t& v ){
    v.comments().clear();
    if( v.is_array() ){
        v.as_array_fmt().fmt = toml::array_format::oneline;
        for( auto& e : v.as_array() )
            OneLine( e );
    }
    else if( v.is_table() ){
        v.as_table_fmt().fmt = toml::table_format::oneline;
        for( auto& kv : v.as_table() )
            OneLine( kv.second );
    }
}

}


std::string ConfigParser::GetTOML( const std::string& name ) const{
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    const value_t* v = Lookup( impl->root, SplitPath( name ) );
    if( v==nullptr || v->is_table() )
        return "";
    value_t copy = *v;
    OneLine( copy );
    std::string s = toml::format( copy );
    while( !s.empty() && ( s.back()=='\n' || s.back()==' ' ) )
        s.pop_back();
    return s;
}


std::string ConfigParser::GetString( const std::string& name, const std::string& def ) const{
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    std::string s;
    const value_t* v = Scalar( Lookup( impl->root, SplitPath( name ) ) );
    if( v!=nullptr && ToStr( *v, s ) )
        return s;
    Log( "cannot find "+name+", using default value '"+def+"'", DETAIL );
    return def;
}


int ConfigParser::GetInt( const std::string& name, bool* found ) const{
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    *found = false;
    const value_t* v = Scalar( Lookup( impl->root, SplitPath( name ) ) );
    if( v==nullptr )
        return 0;
    long long r = 0;
    if( !ToInt( *v, r ) ){
        Log( "Error: "+name+" = "+Describe( *v )+" is not a valid integer", ERR );
        return 0;
    }
    if( !ToInt32( *v, r ) ){
        Log( "Error: "+name+" = "+std::to_string( r )+" does not fit in 32 bits", ERR );
        return 0;
    }
    *found = true;
    return static_cast<int>( r );
}


int ConfigParser::GetInt( const std::string& name, int def ) const{
    bool found = false;
    int a = GetInt( name, &found );
    return found ? a : def;
}


double ConfigParser::GetDouble( const std::string& name, bool* found ) const{
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    *found = false;
    const value_t* v = Scalar( Lookup( impl->root, SplitPath( name ) ) );
    if( v==nullptr )
        return 0;
    double r = 0;
    if( !ToDouble( *v, r ) ){
        Log( "Error: "+name+" = "+Describe( *v )+" is not a valid number", ERR );
        return 0;
    }
    *found = true;
    return r;
}


double ConfigParser::GetDouble( const std::string& name, double def ) const{
    bool found = false;
    double a = GetDouble( name, &found );
    return found ? a : def;
}


float ConfigParser::GetFloat( const std::string& name, bool* found ) const{
    return static_cast<float>( GetDouble( name, found ) );
}


float ConfigParser::GetFloat( const std::string& name, float def ) const{
    bool found = false;
    float a = GetFloat( name, &found );
    return found ? a : def;
}


bool ConfigParser::GetBool( const std::string& name, bool* found ) const{
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    *found = false;
    const value_t* v = Scalar( Lookup( impl->root, SplitPath( name ) ) );
    if( v==nullptr )
        return false;
    bool r = false;
    if( !ToBool( *v, r ) ){
        Log( "Error: "+name+" = "+Describe( *v )+" is not a valid boolean", ERR );
        return false;
    }
    *found = true;
    return r;
}


bool ConfigParser::GetBool( const std::string& name, bool def ) const{
    bool found = false;
    bool a = GetBool( name, &found );
    return found ? a : def;
}


std::map< std::string, std::vector<std::string> > ConfigParser::GetListOfParameters( const std::string& prefix ) const{

    std::map< std::string, std::vector<std::string> > ret;

    // Split "/module/da" into directory "/module/" and partial name "da".
    size_t pos = prefix.rfind( '/' );
    std::string dir = ( pos==std::string::npos ) ? "/" : prefix.substr( 0, pos+1 );
    std::string part = ( pos==std::string::npos ) ? prefix : prefix.substr( pos+1 );

    keys_t keys = SplitPath( dir );
    std::string dir_str = JoinDir( keys );

    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    const value_t* d = Lookup( impl->root, keys );
    if( d==nullptr || !d->is_table() )
        return ret;

    for( const auto& kv : d->as_table() ){
        if( kv.first.compare( 0, part.size(), part )!=0 )
            continue;
        if( kv.second.is_table() )
            ret[ dir_str+kv.first+"/" ].push_back( "dir" );
        else
            ret[ dir_str+kv.first ] = ConvertArray<std::string, std::string>( &kv.second, dir_str+kv.first, "string", ToStr );
    }
    return ret;
}


namespace {

void Flatten( const value_t& tbl, const keys_t& path,
              std::map< std::string, std::map< std::string, std::vector<std::string> > >& out ){
    std::string dir = JoinDir( path );
    for( const auto& kv : tbl.as_table() ){
        if( kv.second.is_table() ){
            keys_t sub = path;
            sub.push_back( kv.first );
            Flatten( kv.second, sub, out );
        }
        else
            out[ dir ][ kv.first ] = ConvertArray<std::string, std::string>( &kv.second, dir+kv.first, "string", ToStr );
    }
}

}


std::map< std::string, std::map< std::string, std::vector<std::string> > > ConfigParser::GetAllParameters() const{
    std::map< std::string, std::map< std::string, std::vector<std::string> > > ret;
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    Flatten( impl->root, keys_t(), ret );
    return ret;
}


int ConfigParser::size() const{
    std::lock_guard<std::recursive_mutex> lock( impl->mtx );
    return static_cast<int>( impl->root.as_table().size() );
}


bool ConfigParser::empty() const{
    return size()==0;
}


void ConfigParser::Print( std::ostream& os, const std::string& prefix ) const{
    std::istringstream ss( ToString() );
    std::string line;
    while( std::getline( ss, line ) )
        os << prefix << line << '\n';
    os << std::endl;
}


void ConfigParser::Print() const{
    std::ostringstream ss;
    Print( ss, "  " );
    plrsLogger::Instance().Print( "Configuration:\n"+ss.str(), INFO );
}
