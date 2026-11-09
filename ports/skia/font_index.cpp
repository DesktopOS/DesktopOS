/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Writes the installed fonts' index
 *   Desktop Skia Port
 **********************************************************/
// font-index OUTPUT FONT...
#include <cstdio>
#include <skia/fonts.h>
#include <string>
#include <vector>

int main(int count, char **arguments) {
  if (count < 3) {
    std::fprintf(stderr, "usage: %s output font...\n", arguments[0]);
    return 1;
  }
  if (!desktop::skia::writeFontIndex({arguments + 2, arguments + count}, arguments[1])) {
    std::fprintf(stderr, "%s: could not index the fonts into %s\n", arguments[0], arguments[1]);
    return 1;
  }
  return 0;
}
