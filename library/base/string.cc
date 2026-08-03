/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   String routines
 *   Desktop Base Library
 **********************************************************/
#include <base/string.h>

namespace desktop::base {

unsigned long stringLength(const char *text) {
  unsigned long length = 0;
  while (text[length]) {
    ++length;
  }

  return length;
}
} // namespace desktop::base
