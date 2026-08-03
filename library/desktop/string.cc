/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   String routines
 *   Desktop Core Library
 **********************************************************/
#include <desktop/string.h>

namespace desktop {

unsigned long stringLength(const char *text) {
  unsigned long length = 0;
  while (text[length]) {
    ++length;
  }

  return length;
}
} // namespace desktop
