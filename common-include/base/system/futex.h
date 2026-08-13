/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Futex system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// Parks the calling thread on a word of its own memory, having first checked that the word still
// holds `expected`. kNotReady when it does not, which is the whole point: a thread reaching here
// has already lost a compare and exchange, and the check closes the window between losing it and
// parking, in which the holder may have let go and woken nobody.
//
// This is the other blocking call, and the one ports are not for. A port is how a program is told
// that something it named is ready; this is how one thread waits for another to let go of a word.
// A port would need a handle and a queue object for every lock in a program, and a lock has to work
// where nothing can be allocated.
//
// Two processes waiting on a word in memory they share are waiting on the same word, whatever
// addresses they each mapped it at.
//
// The timeout is in microseconds, with -1 waiting for as long as it takes; anything below is
// kInvalid, and a zero timeout is a check with no wait. A wait that reaches its timeout is
// kTimedOut, which is what tells a condition variable with a deadline that the deadline is what
// happened rather than the word.
//
// Waking early without the word having changed is possible, so a caller re-reads it and parks
// again rather than assuming what it was woken for.
SystemCall SystemCallError futexWait(int *address, int expected, int64_t timeout);

// Wakes up to `count` threads parked on the word, and says nothing about how many there were: a
// waker holds the lock rather than the waiters, and how many were waiting is not a question it can
// act on. Waking nobody is success.
SystemCall SystemCallError futexWake(int *address, size_t count);
} // namespace desktop::base

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>
