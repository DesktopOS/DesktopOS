/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot command line
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <desktop/export.h>
#include <optional>
#include <string>
#include <string_view>

// The boot command line the kernel stored, and the one parser of its words. See
// library/commandline.md for the options and who reads each.
namespace desktop::base {

// The whole line, empty if there is none.
Export std::string commandLine();

// The value of `key=value` on `line`, or nothing when the key is absent.
//
// The last occurrence wins, and only whole words match, so "user=" does not find "xuser=". Words
// without `=` and keys nobody reads are ignored rather than rejected, so a typo cannot stop a boot.
// An empty value (`trace=`) is present and empty, which differs from absent.
Export std::optional<std::string> commandLineOption(std::string_view line, std::string_view key);

// The same, of the stored line.
Export std::optional<std::string> commandLineOption(std::string_view key);

} // namespace desktop::base
