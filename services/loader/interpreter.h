/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Interpreter lines and the POSIX program directories
 *   Desktop Loader
 **********************************************************/
#pragma once
#include <filesystem/name.h>

#include <cstddef>
#include <string>
#include <string_view>

namespace desktop::loader {

// What a file's `#!` line names. See library/loader.md#interpreter-lines.
struct InterpreterLine {
  // Whether the file starts with `#!` at all. One that does not is left to be started as an image.
  bool present = false;

  // Whether the line names an interpreter that can be started: an absolute path, within the first
  // kInterpreterLineLimit bytes.
  bool valid = false;

  std::string interpreter;

  // Everything after the interpreter's name, blanks trimmed from both ends, as one argument, as
  // Linux passes it. Empty when there is nothing there.
  std::string argument;
};

// How much of a file the line must fit in, newline included, as Linux's BINPRM_BUF_SIZE.
constexpr size_t kInterpreterLineLimit = 256;

// Reads the interpreter line at the start of `file`, which may be the whole file or its first
// kInterpreterLineLimit bytes or more.
inline InterpreterLine readInterpreterLine(std::string_view file) {
  InterpreterLine line;
  if (!file.starts_with("#!")) {
    return line;
  }
  line.present = true;

  auto text = file.substr(2, kInterpreterLineLimit - 2);
  auto end = text.find('\n');
  if (end == std::string_view::npos) {
    // A line that does not end within the limit would be cut short, and the interpreter it names
    // might be a different one. A file that ends there is the whole line.
    if (file.size() > kInterpreterLineLimit) {
      return line;
    }
    end = text.size();
  }
  text = text.substr(0, end);

  auto blank = [](char c) { return (c == ' ') || (c == '\t'); };
  auto skip = [&](std::string_view from) {
    size_t at = 0;
    while ((at < from.size()) && blank(from[at])) {
      ++at;
    }
    return from.substr(at);
  };

  text = skip(text);
  size_t name = 0;
  while ((name < text.size()) && !blank(text[name]) && (text[name] != '\0')) {
    ++name;
  }
  line.interpreter = std::string(text.substr(0, name));

  auto rest = skip(text.substr(name));
  while (!rest.empty() && blank(rest.back())) {
    rest.remove_suffix(1);
  }
  line.argument = std::string(rest);

  line.valid = line.interpreter.starts_with('/') && (rest.find('\0') == std::string_view::npos);
  return line;
}

// /bin and /usr/bin, the names POSIX programs and scripts give the system's command-line programs,
// are links to `tools`, /Desktop/Tools (services/files.md#posix-names). A path under either is
// returned under `tools` instead, so /bin/sh starts as the installed sh does, with its declaration;
// any other path is returned as it is. Names are matched ignoring case, as the volumes match them.
inline std::string posixProgramPath(std::string_view path, std::string_view tools) {
  if (!path.starts_with('/')) {
    return std::string(path);
  }

  auto component = [&](size_t &at) {
    while ((at < path.size()) && (path[at] == '/')) {
      ++at;
    }
    auto start = at;
    while ((at < path.size()) && (path[at] != '/')) {
      ++at;
    }
    return path.substr(start, at - start);
  };

  size_t at = 0;
  auto first = component(at);
  if (filesystem::sameName(first, "usr")) {
    first = component(at);
  } else if (!filesystem::sameName(first, "bin")) {
    return std::string(path);
  }
  if (!filesystem::sameName(first, "bin")) {
    return std::string(path);
  }

  // What follows the directory, which must name something in it.
  auto rest = path.substr(at);
  if (rest.find_first_not_of('/') == std::string_view::npos) {
    return std::string(path);
  }
  return std::string(tools) + std::string(rest);
}
} // namespace desktop::loader
