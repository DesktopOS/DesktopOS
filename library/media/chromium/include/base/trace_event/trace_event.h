// Chromium's trace events, which compile to nothing here.
#pragma once

#define TRACE_EVENT0(category, name) static_assert(true)
#define TRACE_EVENT1(category, name, ...) static_assert(true)
#define TRACE_EVENT2(category, name, ...) static_assert(true)
#define TRACE_EVENT(category, name, ...) static_assert(true)
