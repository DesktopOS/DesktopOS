/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   String routines
 *   Desktop Base Library
 **********************************************************/
#include <base/string.h>
#include <string.h>

namespace desktop::base {

unsigned long stringLength(const char *text) { return strlen(text); }
} // namespace desktop::base
