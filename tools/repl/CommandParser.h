#pragma once

#include "SharedState.h"
#include <string>

namespace ideath { namespace repl {

/// Parse a command line and update the shared state accordingly.
/// Returns false if the command is "quit" or "exit".
bool parseCommand(const std::string& line, SharedState& shared);

/// A number, or `fallback` for anything else.  "nan" and "inf" parse as
/// floats but are not settings: they get the fallback too.
float parseFloat(const std::string& s, float fallback);

/// Print available commands.
void printHelp();

}} // namespace ideath::repl
