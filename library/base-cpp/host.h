/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The base library on the build machine
 *   Desktop Base Library
 **********************************************************/
#pragma once

// What host.cpp adds for a program built for the build machine that runs code written against the
// base library: where its log lines go. See host.cpp for what it implements and what it leaves out.
namespace desktop::base {

// Receives each line logged, formatted, with its level's name ("debug", "info", "warning", "error"
// or "fatal"). Without one, warnings and worse go to standard error and the rest is dropped.
using HostLogSink = void (*)(const char *level, const char *line, void *context);

// Replaces the sink, or with null restores the default.
void setHostLogSink(HostLogSink sink, void *context);
} // namespace desktop::base
