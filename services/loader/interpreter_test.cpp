/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Interpreter line and POSIX program directory tests
 *   Desktop Loader
 **********************************************************/
#include "interpreter.h"

#include <cstdio>
#include <string>

using desktop::loader::kInterpreterLineLimit;
using desktop::loader::posixProgramPath;
using desktop::loader::readInterpreterLine;

namespace {

int failures = 0;

void expect(bool condition, const char *what) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", what);
    ++failures;
  }
}

bool names(std::string_view file, const char *interpreter, const char *argument) {
  auto line = readInterpreterLine(file);
  return line.present && line.valid && (line.interpreter == interpreter) &&
         (line.argument == argument);
}
} // namespace

int main() {
  expect(!readInterpreterLine("\x7f"
                              "ELF")
              .present,
         "An image was read as a script.");
  expect(!readInterpreterLine("").present, "An empty file was read as a script.");
  expect(!readInterpreterLine("# !/bin/sh\n").present, "A comment was read as a #! line.");

  expect(names("#!/bin/sh\necho\n", "/bin/sh", ""), "A plain line was misread.");
  expect(names("#! \t/bin/sh \t\n", "/bin/sh", ""), "Blanks around the name were kept.");
  expect(names("#!/usr/bin/env python3 -u \n", "/usr/bin/env", "python3 -u"),
         "The rest of the line was not one argument.");
  expect(names("#!/bin/sh", "/bin/sh", ""), "A file that is only its line was refused.");

  auto relative = readInterpreterLine("#!sh\n");
  expect(relative.present && !relative.valid, "A relative interpreter was accepted.");
  auto empty = readInterpreterLine("#!\n");
  expect(empty.present && !empty.valid, "A line naming nothing was accepted.");

  // A line that fits exactly, and one a byte too long, in a file longer than the limit.
  std::string fits = "#!/bin/" + std::string(kInterpreterLineLimit - 8, 'x') + "\n";
  expect(readInterpreterLine(fits + "more").valid, "A line at the limit was refused.");
  std::string over = "#!/bin/" + std::string(kInterpreterLineLimit - 7, 'x') + "\n";
  auto cut = readInterpreterLine(over + "more");
  expect(cut.present && !cut.valid, "A line past the limit was cut short and run.");

  const char *tools = "/Desktop/Tools";
  expect(posixProgramPath("/bin/sh", tools) == "/Desktop/Tools/sh", "/bin was not mapped.");
  expect(posixProgramPath("/usr/bin/env", tools) == "/Desktop/Tools/env",
         "/usr/bin was not mapped.");
  expect(posixProgramPath("//BIN//sh", tools) == "/Desktop/Tools//sh",
         "/bin was not matched ignoring case and doubled slashes.");
  expect(posixProgramPath("/bin", tools) == "/bin", "/bin itself was mapped.");
  expect(posixProgramPath("/bin/", tools) == "/bin/", "/bin/ itself was mapped.");
  expect(posixProgramPath("/usr/share/x", tools) == "/usr/share/x", "/usr/share was mapped.");
  expect(posixProgramPath("/binary/x", tools) == "/binary/x", "A prefix of a name was mapped.");
  expect(posixProgramPath("/Home/bin/x", tools) == "/Home/bin/x", "A bin below / was mapped.");
  expect(posixProgramPath("sh", tools) == "sh", "A bare name was mapped.");

  return failures ? 1 : 0;
}
