#ifndef CONFIGPARSER_H
#define CONFIGPARSER_H 1

#include <cstdint>
#include <map>
#include <memory>
#include <ostream>
#include <istream>
#include <string>
#include <vector>


//! ConfigParser reads TOML configuration files and commandline arguments and makes them available to each module.

//! Parameters are addressed with directory-like paths: "/module/daq/lib" refers to key "lib"
//! in table [module.daq] of the TOML file. Commandline arguments are stored under "/cmdl/".
//!
//! Getters convert between types where it makes sense: a TOML integer can be read with GetString,
//! a commandline string "10" can be read with GetInt, and a scalar can be read as a 1-element array.
//!
//! A table may contain the key `include = "other.toml"` (or an array of file names).
//! The included file is merged into that table; relative paths are relative to the including file.
//!
//! All methods are thread-safe.
//! The TOML library (toml11) is an implementation detail and is not exposed by this header.

class ConfigParser {

public:

    ConfigParser();
        //!< Default constructor.

    explicit ConfigParser( const char* filename );
        //!< Reads parameters from the given TOML file.

    ConfigParser( int argc, char* argv[] );
        //!< Parses commandline arguments (see LoadCmdl).

    ~ConfigParser();

    ConfigParser( const ConfigParser& rhs );

    ConfigParser& operator=( const ConfigParser& rhs );


    //======= Operations on entire structure ======================================

    int LoadCmdl( int argc, char* argv[], const std::map<std::string, std::string>& aliases = {} );
        //!< Stores commandline arguments under /cmdl/: "--key v1 v2" becomes /cmdl/key = ["v1","v2"],
        //!< a flag without values becomes true.
        //!< aliases maps short names to full names, e.g. {"t","time"} stores "-t 10" as /cmdl/time.
        //!< If --cfg or --config is given, that file is loaded as well.
        //!< Then every "--set KEY=VALUE" (or -s, repeatable, several per option) overrides a parameter
        //!< of the configuration files, see Override().
        //!< Returns -1 if the config file could not be loaded or an override is invalid, 0 otherwise.

    int LoadFile( const std::string& filename );
        //!< Loads a TOML file and merges it into the existing parameters.
        //!< On error, prints a message with the line and column, leaves parameters unchanged and returns -1.
        //!< Returns 0 on success.

    int LoadString( const std::string& toml_text, const std::string& name = "string" );
        //!< Same as LoadFile but parses TOML text directly.

    void Clear();
        //!< Remove all parameters.

    std::string GetConfigFileTxt() const;
        //!< Returns the raw text of every file loaded so far, in load order.

    std::string ToString() const;
        //!< Returns all parameters (files merged with commandline) as TOML text.

    void Serialize( std::ostream& os ) const;
        //!< Writes all parameters to a byte stream (a small header followed by ToString()).
        //!< Useful to store the configuration in a raw output file.

    bool Deserialize( std::istream& is );
        //!< Replaces the parameters with the contents written by Serialize. Returns false on error.
        //!< Also reads the binary format of polaris versions before the TOML parser (e.g. in old raw data files).


    //======= Operation on individual parameters ==============================

    int Override( const std::string& assignment );
        //!< Sets one parameter from "KEY=VALUE", replacing any existing value.
        //!< KEY is a path ("/module/daq/board0/address") or a TOML dotted key
        //!< ("module.daq.board0.address", 'module.daq."board*".enable').
        //!< VALUE is read as a TOML value (3, 0xEE000000, 1.5, true, "text", [1, 2], {a = 1});
        //!< anything that is not valid TOML is taken as a string, so label=NaI-anode works unquoted.
        //!< An inline table is merged into an existing table.
        //!< The override is appended to GetConfigFileTxt() so that recorded configurations show it.
        //!< Returns -1 (and changes nothing) if KEY is invalid or VALUE would replace a table by a value.

    int AddParameter( const std::string& name, const std::string& value );
        //!< Adds a string value at path name. If the parameter already exists, it becomes an array and value is appended.

    int RemoveParameter( const std::string& name );
        //!< Removes the parameter (or directory) at path name.

    int RemoveParameter( const std::string& name, const std::string& value );
        //!< Removes only the array elements whose string form equals value.

    bool Find( const std::string& name ) const;
        //!< Returns true if the parameter or directory exists.

    std::vector<std::string> GetStrArray( const std::string& name ) const;
        //!< Returns the parameter as vector of strings. Empty vector if not found.

    std::vector<int> GetIntArray( const std::string& name ) const;

    std::vector<float> GetFloatArray( const std::string& name ) const;

    std::vector<double> GetDoubleArray( const std::string& name ) const;

    std::vector<bool> GetBoolArray( const std::string& name ) const;

    std::string GetString( const std::string& name ) const;
        //!< Returns the parameter (or the first element of an array) as string. Empty string if not found.

    std::string GetString( const std::string& name, const std::string& def ) const;
        //!< Returns def if not found.

    std::string GetTOML( const std::string& name ) const;
        //!< Returns the parameter as a TOML value on one line, as it would be written in a file:
        //!< strings quoted, arrays as [1, 2, 3], without comments. Empty string if not found or
        //!< if name is a table. Used to pass parameters on with their types.

    int GetInt( const std::string& name, bool* found ) const;
        //!< *found is set false if the parameter is missing or cannot be converted.
        //!< Values up to 0xFFFFFFFF are accepted and returned with the same 32-bit pattern (e.g. VME addresses).

    int GetInt( const std::string& name, int def ) const;

    float GetFloat( const std::string& name, bool* found ) const;

    float GetFloat( const std::string& name, float def ) const;

    double GetDouble( const std::string& name, bool* found ) const;

    double GetDouble( const std::string& name, double def ) const;

    bool GetBool( const std::string& name, bool* found ) const;
        //!< Accepts TOML booleans, integers, and strings true/false/yes/no/on/off/1/0 (case-insensitive).

    bool GetBool( const std::string& name, bool def ) const;

    std::map< std::string, std::vector<std::string> > GetListOfParameters( const std::string& prefix ) const;
        //!< Lists entries of the directory part of prefix whose name starts with the remainder of prefix.
        //!< Sub-directories are returned as "/dir/sub/" with value {"dir"}; parameters as "/dir/param" with their values.
        //!< Example: GetListOfParameters("/module/") returns "/module/daq/", "/module/recorder/", ...

    std::map< std::string, std::map< std::string, std::vector<std::string> > > GetAllParameters() const;
        //!< Returns every parameter as directory -> (name -> values as strings), e.g.
        //!< result["/setup/hv/"]["voltage"] == {"-800"}. Only directories that directly contain
        //!< parameters are listed. This is the layout of the parameter map of polaris < 1.1.3.

    int size() const;
        //!< Number of top-level entries.

    bool empty() const;

    void Print( std::ostream& os, const std::string& prefix = "" ) const;
        //!< Prints all parameters as TOML, each line preceded by prefix.

    void Print() const;
        //!< Prints all parameters through plrsLogger at INFO level.

private:

    struct Impl;
    std::unique_ptr<Impl> impl;

    bool DeserializeLegacy( std::istream& is, uint32_t total_bytes );
};

#endif
