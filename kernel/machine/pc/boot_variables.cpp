/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The firmware's boot variables
 *   Desktop Kernel Core Component
 **********************************************************/
#include "runtime_services.h"

#include <base/system/system.h>
#include <kernel/boot_variables.h>

namespace desktop::kernel {
namespace {

// The vendor of the variables the UEFI specification defines.
constexpr runtimeservices::Guid kGlobal{
    0x8be4df61, 0x93ca, 0x11d2, {0xaa, 0x0d, 0x00, 0xe0, 0x98, 0x03, 0x2b, 0x8c}};

// `BootOrder`, or `Boot####` with the number in uppercase hexadecimal.
struct Name {
  Name(BootVariable variable, uint16_t number) {
    if (variable == BootVariable::kOrder) {
      return;
    }
    for (unsigned digit = 0; digit < 4; ++digit) {
      text[4 + digit] = u"0123456789ABCDEF"[(number >> (12 - 4 * digit)) & 0xf];
    }
    text[8] = 0;
  }

  char16_t text[10] = u"BootOrder";
};
} // namespace

SystemCallError machineBootVariableRead(BootVariable variable, uint16_t number, void *data,
                                        size_t &size) {
  return runtimeservices::getVariable(Name(variable, number).text, kGlobal, data, size);
}

SystemCallError machineBootVariableWrite(BootVariable variable, uint16_t number, const void *data,
                                         size_t size) {
  return runtimeservices::setVariable(Name(variable, number).text, kGlobal, data, size);
}
} // namespace desktop::kernel
