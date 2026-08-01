/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Acpi driver
 *   Desktop Core Driver
 **********************************************************/
#include "AcpiDesktop.h"

namespace desktop::drivers {

Facs::Facs(const ACPI_TABLE_FACS *header)
    : Object("/System/Devices/Acpi/FACS", InternalFlags::kPersistent), m_header(header) {
  initializationComplete();
}

size_t Facs::getAttribute(const std::string &name, void *buffer, size_t length) {
  auto attr = parseAttributeName(name);
  if (attr.first != AttributeNamespace::kDevice) {
    return Object::getAttribute(name, buffer, length);
  }

  if (attr.second == "HardwareSignature") {
    if (length >= sizeof(UINT32)) {
      *reinterpret_cast<UINT32 *>(buffer) = m_header->HardwareSignature;
    }

    return sizeof(UINT32);
  }

  throw NotFoundException();
}

std::vector<std::string> Facs::getAttributeList() {
  std::vector<std::string> list;
  list.push_back("Device.HardwareSignature");
  return Object::getAttributeList(list);
}

Rsdp::Rsdp(const ACPI_TABLE_RSDP *header)
    : Object("/System/Devices/Acpi/RSDP", InternalFlags::kPersistent), m_header(header) {
  initializationComplete();
}

size_t Rsdp::getAttribute(const std::string &name, void *buffer, size_t length) {
  auto attr = parseAttributeName(name);
  if (attr.first != AttributeNamespace::kDevice) {
    return Object::getAttribute(name, buffer, length);
  }

  if (attr.second == "Checksum") {
    if (length >= sizeof(UINT8)) {
      *reinterpret_cast<UINT8 *>(buffer) = m_header->Checksum;
    }

    return sizeof(UINT8);
  }

  throw NotFoundException();
}

std::vector<std::string> Rsdp::getAttributeList() {
  std::vector<std::string> list;
  list.push_back("Device.Checksum");
  return Object::getAttributeList(list);
}

Table::Table(const char *name, const ACPI_TABLE_HEADER *header)
    : Object(std::string("/System/Devices/Acpi/") + name, InternalFlags::kPersistent),
      m_header(header) {
  initializationComplete();
}

size_t Table::getAttribute(const std::string &name, void *buffer, size_t length) {
  auto attr = parseAttributeName(name);
  if (attr.first != AttributeNamespace::kDevice) {
    return Object::getAttribute(name, buffer, length);
  }

  if (attr.second == "Revision") {
    if (length >= sizeof(UINT8)) {
      *reinterpret_cast<UINT8 *>(buffer) = m_header->Revision;
    }

    return sizeof(UINT8);
  }

  throw NotFoundException();
}

std::vector<std::string> Table::getAttributeList() {
  std::vector<std::string> list;
  list.push_back("Device.Revision");
  return Object::getAttributeList(list);
}

uint64_t Table::getSize() const { return m_header->Length; }

uint64_t Table::read(void *value, uint64_t length, uint64_t start) {
  auto size = m_header->Length;
  if (start >= size) {
    return 0;
  }

  length = std::min(size - start, length);
  memcpy(value, addPtr(m_header, start), length);
  return length;
}

void Table::setAttribute(const std::string &name, const void *buffer, size_t length,
                         AttributeFlags flags) {
  auto attr = parseAttributeName(name);
  if (attr.first != AttributeNamespace::kDevice) {
    Object::setAttribute(name, buffer, length, flags);
  }

  if (attr.second == "InitializationComplete") {
    FinalInitialization();
  } else {
    throw NotFoundException();
  }
}
} // namespace desktop::drivers
