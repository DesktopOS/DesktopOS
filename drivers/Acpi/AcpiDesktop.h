/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Acpi driver
 *   Desktop Core Driver
 **********************************************************/
#include <cstdarg>
#include <x86intrin.h>
#include <muon/debug.h>
#include <muon/io.h>
#include <muon/kernel.h>
#include <muon/memory.h>
#include <muon/object.h>
#include <muon/process.h>
#include <muon/sync.h>

extern "C"
{
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "acpi.h"
#pragma clang diagnostic pop
}

using namespace Desktop;
using namespace Desktop::Kernel;

#define THROW_ON_FAILURE(x)                \
    if (x != AE_OK)                        \
    {                                      \
        DbgPrintf("Acpi failure: %x", x);  \
        throw InvalidOperationException(); \
    }

namespace Desktop::Drivers
{
    class Device : public Object
    {
    public:
        Device(const char *name, const ACPI_DEVICE_INFO *info);
    };

    class Facs : public Object
    {
    public:
        Facs(const ACPI_TABLE_FACS *header);
        size_t GetAttribute(const std::string &name, void *buffer, size_t length) override;
        std::vector<std::string> GetAttributeList() override;

    private:
        const ACPI_TABLE_FACS *m_header;
    };

    class Power : public Object
    {
    public:
        Power();
        void SetAttribute(const std::string &name,
                          const void *buffer,
                          size_t length,
                          AttributeFlags flags) override;
    };

    class Rsdp : public Object
    {
    public:
        Rsdp(const ACPI_TABLE_RSDP *header);
        size_t GetAttribute(const std::string &name, void *buffer, size_t length) override;
        std::vector<std::string> GetAttributeList() override;

    private:
        const ACPI_TABLE_RSDP *m_header;
    };

    class Table : public Object
    {
    public:
        Table(const char *name, const ACPI_TABLE_HEADER *header);
        size_t GetAttribute(const std::string &name, void *buffer, size_t length) override;
        std::vector<std::string> GetAttributeList() override;
        uint64_t GetSize() const override;
        uint64_t Read(void *buffer, uint64_t length, uint64_t start) override;
        void SetAttribute(const std::string &name,
                          const void *buffer,
                          size_t length,
                          AttributeFlags flags) override;

    private:
        const ACPI_TABLE_HEADER *m_header;
    };

    void FinalInitialization();
}
