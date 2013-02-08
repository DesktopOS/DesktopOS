/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Driver manager
*   Desktop Kernel Core Component
**********************************************************/
#include <elf.h>
#include <exceptions.h>
#include <io.h>
#include <kernel.h>
#include <malloc.h>
#include <memory>
#include <process.h>
#include <runtime.h>
#include <string>
using namespace Kernel;


Driver::Driver(const std::string& path, int flags, void* address)
    : Object(CreateObjectFlags::NotPersistent), m_control(nullptr), m_query(nullptr),
    m_read(nullptr), m_write(nullptr)
{
    std::shared_ptr<char> fileContents;
    char* image;

    if (address)
    {
        // If address is specified, the driver has already been loaded into memory.
        image = reinterpret_cast<char*>(address);
    }
    else
    {
        auto file = Open(path);
        fileContents.reset(new char[file->GetSize()]);
        image = fileContents.get();
        file->Read(image, file->GetSize());
    }

    // Set up driver information for use by ParseElf.
    ElfInfo elfInfo;
    elfInfo.name = FilenameFromPath(path);
    elfInfo.image = image;
    elfInfo.type = ElfInfo::Type::Driver;

    // Load the driver and perform dynamic linking.
    Loader::ParseElf(elfInfo);

    // Find known DriverExport functions.
    _InitFunction _initFunction = nullptr;
    InitializeDriverFunction initializeDriverFunction = nullptr;

    auto symbol = reinterpret_cast<ElfSymbol*>(elfInfo.symTab);
    auto upperBound = symbol + elfInfo.symTabSz / elfInfo.symEnt;
    for (; symbol < upperBound; symbol++)
    {
        if (symbol->GetBinding() == ElfSymbol::BindingType::STB_GLOBAL)
        {
            if (!strcmp("_init", elfInfo.strTab + symbol->name))
            {
                _initFunction = reinterpret_cast<_InitFunction>(elfInfo.base + symbol->value);
            }
            else if (!strcmp("AddDevice", elfInfo.strTab + symbol->name))
            {
                m_addDevice = reinterpret_cast<AddDeviceFunction>(elfInfo.base + symbol->value);
            }
            else if (!strcmp("Control", elfInfo.strTab + symbol->name))
            {
                m_control = reinterpret_cast<ControlFunction>(elfInfo.base + symbol->value);
            }
            else if (!strcmp("InitializeDriver", elfInfo.strTab + symbol->name))
            {
                initializeDriverFunction = reinterpret_cast<InitializeDriverFunction>(
                    elfInfo.base + symbol->value);
            }
            else if (!strcmp("Query", elfInfo.strTab + symbol->name))
            {
                m_query = reinterpret_cast<QueryFunction>(elfInfo.base + symbol->value);
            }
            else if (!strcmp("Read", elfInfo.strTab + symbol->name))
            {
                m_read = reinterpret_cast<ReadFunction>(elfInfo.base + symbol->value);
            }
            else if (!strcmp("Write", elfInfo.strTab + symbol->name))
            {
                m_write = reinterpret_cast<WriteFunction>(elfInfo.base + symbol->value);
            }
        }
    }

    if (!_initFunction || !initializeDriverFunction)
    {
        throw UnresolvedSymbolException();
    }
    //
    // Call _init, which will call global constructors and initialize
    // exceptions. Then call InitializeDriver, which allows the driver to
    // perform initialization tasks.
    //
    _initFunction();
    initializeDriverFunction(MakeShared());
}

DriverRAII Driver::Create(const std::string& path, int flags, void* address)
{
    if (path.empty())
    {
        throw InvalidParameterException();
    }

    Driver* newDriver = new Driver(path, flags, address);
    std::string fullPath("/System/Drivers/");
    fullPath.append(FilenameFromPath(path));

    {
        Lock lock(ObjectManager::GlobalLock);
        bool alreadyExists, isDirectory;
        auto token = ObjectManager::ValidatePath(fullPath, &alreadyExists, &isDirectory);
        if (alreadyExists || !isDirectory)
        {
            throw AlreadyExistsException();
        }

        ObjectManager::Add(fullPath, newDriver, token);
        return newDriver->MakeShared();
    }
}

DriverRAII Driver::MakeShared()
{
    Reference();
    return std::shared_ptr<Driver>(this, std::mem_fn(&Driver::Close));
}