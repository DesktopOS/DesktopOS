/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Runtime loading fixture
 *   Desktop Test Suite
 **********************************************************/
#include <desktop/export.h>

// An object that needs the test plugin, opened after the plugin was opened on its own.
//
// Both are opened locally, so the plugin is in another open's group. Binding this object must still
// reach it, since a dependency is in scope however it came to be loaded.
namespace {
using Vector = double __attribute__((ext_vector_type(4)));
} // namespace

extern "C" {
int pluginAnswer();
extern thread_local int pluginTlsValue;
Export thread_local int dependentTlsValue = 71;

// Exported so the compiler cannot specialize away the input vector at its one local call.
[[gnu::noinline]] Export Vector dependentTlsAdd(Vector input) {
  auto value = static_cast<double>(dependentTlsValue);
  return input + Vector{value, value, value, value};
}

// Keep vector values live across the descriptor call, including the upper YMM half on x86-64.
Export bool dependentTlsRegisters() {
  auto result = dependentTlsAdd(Vector{1, 2, 3, 4});
  auto value = dependentTlsValue;
  return result[0] == value + 1 && result[1] == value + 2 && result[2] == value + 3 &&
         result[3] == value + 4;
}

Export int dependentTlsNext() { return dependentTlsValue++; }

Export int *dependentTlsAddress() { return &pluginTlsValue; }

Export int dependentAnswer() { return pluginAnswer() + 1; }
}
