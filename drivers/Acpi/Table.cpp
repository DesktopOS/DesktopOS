/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Acpi driver
 *   Desktop Core Driver
 **********************************************************/
#include "AcpiDesktop.h"

namespace Desktop::Drivers
{

    Facs::Facs(const ACPI_TABLE_FACS *header)
        : Object("/System/Devices/Acpi/FACS", InternalFlags::Persistent), m_header(header)
    {
        InitializationComplete();
    }

    size_t Facs::GetAttribute(const std::string &name, void *buffer, size_t length)
    {
        auto attr = ParseAttributeName(name);
        if (attr.first != AttributeNamespace::Device)
        {
            return Object::GetAttribute(name, buffer, length);
        }

        if (attr.second == "HardwareSignature")
        {
            if (length >= sizeof(UINT32))
            {
                *reinterpret_cast<UINT32 *>(buffer) = m_header->HardwareSignature;
            }

            return sizeof(UINT32);
        }

        throw NotFoundException();
    }

    std::vector<std::string> Facs::GetAttributeList()
    {
        std::vector<std::string> list;
        list.push_back("Device.HardwareSignature");
        return Object::GetAttributeList(list);
    }

    Rsdp::Rsdp(const ACPI_TABLE_RSDP *header)
        : Object("/System/Devices/Acpi/RSDP", InternalFlags::Persistent), m_header(header)
    {
        InitializationComplete();
    }

    size_t Rsdp::GetAttribute(const std::string &name, void *buffer, size_t length)
    {
        auto attr = ParseAttributeName(name);
        if (attr.first != AttributeNamespace::Device)
        {
            return Object::GetAttribute(name, buffer, length);
        }

        if (attr.second == "Checksum")
        {
            if (length >= sizeof(UINT8))
            {
                *reinterpret_cast<UINT8 *>(buffer) = m_header->Checksum;
            }

            return sizeof(UINT8);
        }

        throw NotFoundException();
    }

    std::vector<std::string> Rsdp::GetAttributeList()
    {
        std::vector<std::string> list;
        list.push_back("Device.Checksum");
        return Object::GetAttributeList(list);
    }

    Table::Table(const char *name, const ACPI_TABLE_HEADER *header)
        : Object(std::string("/System/Devices/Acpi/") + name,
                 InternalFlags::Persistent),
          m_header(header)
    {
        InitializationComplete();
    }

    size_t Table::GetAttribute(const std::string &name, void *buffer, size_t length)
    {
        auto attr = ParseAttributeName(name);
        if (attr.first != AttributeNamespace::Device)
        {
            return Object::GetAttribute(name, buffer, length);
        }

        if (attr.second == "Revision")
        {
            if (length >= sizeof(UINT8))
            {
                *reinterpret_cast<UINT8 *>(buffer) = m_header->Revision;
            }

            return sizeof(UINT8);
        }

        throw NotFoundException();
    }

    std::vector<std::string> Table::GetAttributeList()
    {
        std::vector<std::string> list;
        list.push_back("Device.Revision");
        return Object::GetAttributeList(list);
    }

    uint64_t Table::GetSize() const
    {
        return m_header->Length;
    }

    uint64_t Table::Read(void *value, uint64_t length, uint64_t start)
    {
        auto size = m_header->Length;
        if (start >= size)
        {
            return 0;
        }

        length = std::min(size - start, length);
        memcpy(value, AddPtr(m_header, start), length);
        return length;
    }

    void Table::SetAttribute(const std::string &name,
                             const void *buffer,
                             size_t length,
                             AttributeFlags flags)
    {
        auto attr = ParseAttributeName(name);
        if (attr.first != AttributeNamespace::Device)
        {
            Object::SetAttribute(name, buffer, length, flags);
        }

        if (attr.second == "InitializationComplete")
        {
            FinalInitialization();
        }
        else
        {
            throw NotFoundException();
        }
    }
}
