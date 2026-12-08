/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What an operation on a disk says
 *   Desktop Setup Library
 **********************************************************/
#include "report.h"

#include <cstdarg>
#include <cstdio>

namespace desktop::setup {
namespace {

std::string formatted(const char *format, va_list arguments) {
  va_list again;
  va_copy(again, arguments);
  auto length = vsnprintf(nullptr, 0, format, again);
  va_end(again);

  std::string text(length > 0 ? static_cast<size_t>(length) : 0, '\0');
  vsnprintf(text.data(), text.size() + 1, format, arguments);
  return text;
}
} // namespace

bool Report::fail(const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  problem(Problem::kFailed, formatted(format, arguments));
  va_end(arguments);
  return false;
}

bool Report::fail(Problem kind, const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  problem(kind, formatted(format, arguments));
  va_end(arguments);
  return false;
}

void Report::done(const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  step(formatted(format, arguments));
  va_end(arguments);
}
} // namespace desktop::setup
