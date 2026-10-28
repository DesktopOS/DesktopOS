/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Runtime loading fixture
 *   Desktop Test Suite
 **********************************************************/
#include <atomic>
#include <desktop/export.h>
#include <stddef.h>
#include <stdexcept>
#include <string>

// An object nothing links against, which exists to be opened after the process is running.
//
// It is on the system volume beside the libraries a program is built against, because that is where
// the Loader looks for a name -- a DT_NEEDED and a dlopen are the same lookup. Nothing has it as a
// dependency, so a build that stopped placing it would be caught by the suite and by nothing else.
//
// What it is for is the things that can only be checked from the far side of a boundary the linker
// never saw: that a name in here can be found, that a name out there can be reached from in here,
// that a constructor ran before either, that an exception thrown here is caught out there with the
// type it was thrown as, and that a fault in here is reported as being in here.
extern "C" {
Export thread_local int pluginTlsValue = 23;
alignas(8192) Export thread_local int pluginTlsZero[2];
}

namespace {
std::atomic<int> TlsDestroyed{0};
struct TlsMarker {
  std::string text = "initialized TLS string";
  ~TlsMarker() { ++TlsDestroyed; }
};
thread_local TlsMarker Marker;

// Set before anything in this object is called, by the initialiser the Loader names in its reply
// and the process runs. A caller reads it through pluginConstructed to check the ordering held.
std::string *Constructed = nullptr;

struct Construct {
  Construct() {
    Constructed = new std::string("constructed");
    // A constructor must see the initialized template before dlopen returns.
    if (pluginTlsValue == 23 && !pluginTlsZero[0]) {
      pluginTlsValue = 24;
    }
  }
};

const Construct Ran;

// Faults on purpose, in this object rather than in its caller, so the kernel's report names the
// object and tools/faults.py can find the function. The name ends in Child, which is how faults.py
// tells a fault the suite meant from one it did not; noinline keeps the fault in a function of that
// name. The address is in the first page, which nothing maps.
[[gnu::noinline]] void pluginFaultChild() { *reinterpret_cast<volatile int *>(0x7e50) = 1; }
} // namespace

extern "C" {

// The plainest thing an opened object can be asked for: a name that resolves to a function, called
// through a pointer the caller was handed rather than through a relocation.
Export int pluginAnswer() { return 42; }

// Initialized, zero-filled, over-aligned and C++ TLS, reached through compiler-emitted accesses.
Export int pluginTlsCheck(int expected, int next) {
  int failures = 0;
  failures += pluginTlsValue != expected;
  failures += pluginTlsZero[0] != (expected == 23 || expected == 24 ? 0 : expected);
  failures += pluginTlsZero[1] != 0;
  failures += Marker.text != "initialized TLS string";
  pluginTlsValue = next;
  pluginTlsZero[0] = next;
  return failures;
}

Export int pluginTlsDestroyed() { return TlsDestroyed.load(); }

// A name the process finds through the handle rather than in the global scope, and one whose value
// is written by a constructor.
Export const char *pluginConstructed() { return Constructed ? Constructed->c_str() : nullptr; }

// A call out of this object and back. What it exercises is the direction the loader's relocations
// go: this object was bound against the C library the process was already built on, so the string
// below is the process's allocator and its length is the process's C library.
Export size_t pluginMeasure(const char *text) { return std::string(text).size(); }

// Thrown here, caught by the caller. The unwinder has to find this object's frame descriptions
// through dl_iterate_phdr and match the type against the one in libc++, which is the whole point:
// both are things a runtime-loaded object has to join in with rather than bring its own of.
Export void pluginThrow() { throw std::runtime_error("thrown from an opened object"); }

// Never returns: the process is ended by the fault. See pluginFaultChild.
Export void pluginFault() { pluginFaultChild(); }

// Data rather than a function, so that dlsym is checked against both kinds and dladdr has something
// in a writable segment to name.
Export int pluginValue = 7;

// A page of writable data to itself, which the suite makes read-only and writable again with
// mprotect, as a program protecting a library's data would; see apps/testsuite/imageprotection.cpp.
alignas(4096) Export char pluginPage[4096] = {1};

// Defined by the test suite, which exports it, and by nothing else, so the reference below binds to
// the suite's definition in the suite and to nothing in any other program, whichever process placed
// this object first and so made the relocated copy the others share. See
// apps/testsuite/placement.cpp.
[[gnu::weak]] extern int placementDefinition;
Export const int *placementBound() { return &placementDefinition; }
}
