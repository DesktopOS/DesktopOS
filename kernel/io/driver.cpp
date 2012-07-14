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
    : Object(CreateFlags::NotPersistent), m_control(nullptr), m_mount(nullptr), m_read(nullptr),
      m_query(nullptr), m_write(nullptr)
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

    InitFunction initFunction = nullptr;
    InitializeDriverFunction initializeDriverFunction = nullptr;
    for (char* i = elfInfo.symbol; i < elfInfo.string; i += 16)
    {
        ElfSymbol* sym = (ElfSymbol*)i;
        if (sym->info >> 4 == 1)
        {
            if (CompareString("_init", elfInfo.string + sym->name))
            {
                initFunction = reinterpret_cast<InitFunction>(elfInfo.base + sym->value);
            }
            else if (CompareString("InitializeDriver", elfInfo.string + sym->name))
            {
                initializeDriverFunction = reinterpret_cast<InitializeDriverFunction>(elfInfo.base + sym->value);
            }
            if (CompareString("AddDevice", elfInfo.string + sym->name))
                m_addDevice = (void*(*)(Device*))(elfInfo.base + sym->value);
            if (CompareString("Control", elfInfo.string + sym->name))
                m_control = (int(*)(void*, int, int, int, int, int, int))(elfInfo.base + sym->value);
            if (CompareString("Mount", elfInfo.string + sym->name))
                m_mount = (Status(*)(void*, void*, const char*))(elfInfo.base + sym->value);
            if (CompareString("Query", elfInfo.string + sym->name))
                m_query = (fileoffset(*)(void*, void*, QueryType, void*, fileoffset, fileoffset))(elfInfo.base + sym->value);
            if (CompareString("Read", elfInfo.string + sym->name))
                m_read = (fileoffset(*)(IoRequest*, char*, fileoffset,  fileoffset))(elfInfo.base + sym->value);
            if (CompareString("Write", elfInfo.string + sym->name))
                m_write = (fileoffset(*)(IoRequest*, const char*, fileoffset, fileoffset))(elfInfo.base + sym->value);
        }
    }

    if (!initFunction || !initializeDriverFunction)
    {
        throw UnresolvedSymbolException();
    }

    initFunction();
    initializeDriverFunction(this);
}