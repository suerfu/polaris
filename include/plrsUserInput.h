#ifndef PLRSUSERINPUT_H
#define PLRSUSERINPUT_H 1

#include <string>

/// Returns the next whitespace-delimited word typed on standard input, or "" if none is pending.
/// The first call starts a background thread that reads standard input into a thread-safe queue.
std::string getstr();

#endif
