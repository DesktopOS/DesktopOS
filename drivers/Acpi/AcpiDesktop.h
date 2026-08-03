/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Acpi driver
 *   Desktop Core Driver
 **********************************************************/
#include <cstdarg>
#include <desktop/debug.h>
#include <desktop/io.h>
#include <desktop/kernel.h>
#include <desktop/memory.h>
#include <desktop/object.h>
#include <desktop/process.h>
#include <desktop/sync.h>
#include <x86intrin.h>

extern "C" {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
// ACPI_MADT_OEM_DATA is an empty struct: trailing OEM bytes with no fixed
// length. Sizing it 0 in C and 1 here is exactly what upstream intends.
#pragma clang diagnostic ignored "-Wextern-c-compat"
#include "acpi.h"
#pragma clang diagnostic pop
}

using namespace desktop;
using namespace desktop::kernel;

#define THROW_ON_FAILURE(x)                                                                        \
  if (x != AE_OK) {                                                                                \
    DbgPrintf("Acpi failure: %x", x);                                                              \
    throw InvalidOperationException();                                                             \
  }

namespace desktop::drivers {
class Device : public Object {
public:
  Device(const char *name, const ACPI_DEVICE_INFO *info);
};

class Facs : public Object {
public:
  Facs(const ACPI_TABLE_FACS *header);
  size_t getAttribute(const std::string &name, void *buffer, size_t length) override;
  std::vector<std::string> getAttributeList() override;

private:
  const ACPI_TABLE_FACS *header_;
};

class Power : public Object {
public:
  Power();
  void setAttribute(const std::string &name, const void *buffer, size_t length,
                    AttributeFlags flags) override;
};

class Rsdp : public Object {
public:
  Rsdp(const ACPI_TABLE_RSDP *header);
  size_t getAttribute(const std::string &name, void *buffer, size_t length) override;
  std::vector<std::string> getAttributeList() override;

private:
  const ACPI_TABLE_RSDP *header_;
};

class Table : public Object {
public:
  Table(const char *name, const ACPI_TABLE_HEADER *header);
  size_t getAttribute(const std::string &name, void *buffer, size_t length) override;
  std::vector<std::string> getAttributeList() override;
  uint64_t getSize() const override;
  uint64_t read(void *buffer, uint64_t length, uint64_t start) override;
  void setAttribute(const std::string &name, const void *buffer, size_t length,
                    AttributeFlags flags) override;

private:
  const ACPI_TABLE_HEADER *header_;
};

void FinalInitialization();
} // namespace desktop::drivers
