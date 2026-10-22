/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Writing and reading times
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <stddef.h>
#include <time.h>

// strftime() and strptime() over a locale's names and formats, which the caller supplies, so the
// build machine compiles this too and checks it (timeformat_test.cpp). time.cpp gives it the active
// locale's LC_TIME. See library/text.md#times-in-the-c-library.
namespace desktop::base::timeformat {

// What LC_TIME says, all UTF-8. The era formats are empty where a locale has no eras, and then the
// E-modified conversions use the plain ones.
struct Names {
  const char *abbreviatedDays[7];
  const char *days[7];
  const char *abbreviatedMonths[12];
  const char *months[12];
  const char *am;
  const char *pm;
  const char *dateTime; // %c
  const char *date;     // %x
  const char *time;     // %X
  const char *time12;   // %r, "%I:%M:%S %p" when empty
  const char *eraDateTime;
  const char *eraDate;
  const char *eraTime;
};

// The C locale's.
extern const Names kCNames;

// strftime(): the length written, or 0 when it and its terminator do not fit.
size_t format(char *into, size_t size, const char *pattern, const struct tm &fields,
              const Names &names);

// strptime(): the first character not read, or null when the input does not match.
char *parse(const char *input, const char *pattern, struct tm &fields, const Names &names);

} // namespace desktop::base::timeformat
