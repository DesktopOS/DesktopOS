/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Commands' output as files
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <string>
#include <string_view>

namespace desktop::terminal {

// Writes what a command wrote to a file of its own in /User/State/Terminal/Output, for an editor to
// open, and removes those a day old. `name` is what the command is called (commandName). The file's
// path, or empty with errno set.
std::string keepOutput(std::string_view name, std::string_view text);

} // namespace desktop::terminal
