/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Driver manager
*   Desktop Kernel Core Component
**********************************************************/
#include <debug.h>
#include <exceptions.h>
#include <io.h>
#include <kernel.h>
#include <malloc.h>
#include <memory>
#include <process.h>
#include <runtime.h>
#include <string>
#include <elf.h>
using namespace Kernel;


extern bool keUsermode;
extern Process* psSystemProcess;

DriverRAII Kernel::CreateDriver(const std::string& path, int flags, void* address)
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
        return MAKE_DRIVER_RAII(newDriver);
    }
}

Driver::Driver(const std::string& path, int flags, void* address)
    : Object(CreateObjectFlags::NotPersistent), m_control(nullptr), m_query(nullptr),
    m_read(nullptr), m_write(nullptr)
{
    char* image;

    if (address)
    {
        image = reinterpret_cast<char*>(address);
    }
    else
    {
        ObjectRAII file = Open(path);
        image = new char[file->GetSize()];
        file->Read(image, file->GetSize());
    }

    std::string driverName = FilenameFromPath(path);

    ElfInfo elfInfo;
    elfInfo.name = driverName;
    elfInfo.image = image;
    elfInfo.type = ElfInfo::Type::Driver;

    Loader::ParseElf(&elfInfo);

    _InitFunction _initFunction = nullptr;
    InitializeDriverFunction initializeDriverFunction = nullptr;
    for (char* i = elfInfo.symbol; i < elfInfo.string; i += 16)
    {
        ElfSymbol* sym = (ElfSymbol*)i;
        if (sym->info >> 4 == 1)
        {
            if (CompareString("_init", elfInfo.string + sym->name))
            {
                _initFunction = reinterpret_cast<_InitFunction>(elfInfo.base + sym->value);
            }
            else if (CompareString("InitializeDriver", elfInfo.string + sym->name))
            {
                initializeDriverFunction = reinterpret_cast<InitializeDriverFunction>(elfInfo.base + sym->value);
            }
            if (CompareString("AddDevice", elfInfo.string + sym->name))
                m_addDevice = reinterpret_cast<AddDeviceFunction>(elfInfo.base + sym->value);
            if (CompareString("Control", elfInfo.string + sym->name))
                m_control = reinterpret_cast<ControlFunction>(elfInfo.base + sym->value);
            if (CompareString("Query", elfInfo.string + sym->name))
                m_query = reinterpret_cast<QueryFunction>(elfInfo.base + sym->value);
            if (CompareString("Read", elfInfo.string + sym->name))
                m_read = reinterpret_cast<ReadFunction>(elfInfo.base + sym->value);
            if (CompareString("Write", elfInfo.string + sym->name))
                m_write = reinterpret_cast<WriteFunction>(elfInfo.base + sym->value);
        }
    }

    if (!_initFunction || !initializeDriverFunction)
    {
        throw UnresolvedSymbolException();
    }

    _initFunction();
    initializeDriverFunction(this);
}