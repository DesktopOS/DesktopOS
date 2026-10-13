#pragma once

#include "schema.h"
#include <desktop/export.h>
#include <string>
#include <string_view>

// Files a program keeps for itself: what it remembers, such as the launcher's history or how the
// workspaces were arranged, rather than what a person chooses, which is a setting. Each program has
// a directory of its own under /User/State, named for the program, and no schema describes what is
// in it. See library/settings.md, Program state.
namespace desktop::settings::state {

inline constexpr std::string_view kRoot = "/User/State";

// /User/State/<program>/<leaf>.
Export std::string file(std::string_view program, std::string_view leaf);

// A state file's JSON. False with `missing` set when there is no file; false without it when the
// file could not be read or is not JSON, with the reason in `error`.
Export bool read(const std::string &path, Value &into, bool &missing, Diagnostic &error);

// Writes a value as pretty JSON, replacing the file in one request so that a reader finds the old
// file or the new one, and makes the program's directory if it is absent.
Export bool write(const std::string &path, const Value &value, Diagnostic &error);

} // namespace desktop::settings::state
