/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Driver manager
*   Desktop Kernel Core Component
**********************************************************/
#include <malloc.h>
#include <elf.h>
#include <exceptions.h>
#include <io.h>
#include <kernel.h>
#include <memory>
#include <process.h>
#include <runtime.h>
#include <string>
using namespace Kernel;


Driver::Driver(const std::string& path, int flags, void* address)
    : Object(CreateObjectFlags::NotPersistent), m_address(address), m_control(nullptr),
    m_filePath(path), m_notify(nullptr), m_query(nullptr), m_read(nullptr), m_write(nullptr)
{
}

DriverRAII Driver::Create(const std::string& path, int flags, void* address)
{
    if (path.empty())
    {
        throw InvalidParameterException();
    }

    DriverRAII driver;
    std::string fullPath("/System/Drivers/");
    fullPath.append(Path::GetFilename(path));

    {
        Lock lock(ObjectManager::GlobalLock);
        bool alreadyExists, isDirectory;
        auto token = ObjectManager::ValidatePath(fullPath, &alreadyExists, &isDirectory);
        if (alreadyExists || !isDirectory)
        {
            throw AlreadyExistsException();
        }

        Driver* newDriver = new Driver(path, flags, address);
        ObjectManager::Add(fullPath, newDriver, token);
        driver = newDriver->MakeShared();
    }

    try
    {
        driver->Initialize();
    }
    catch (...)
    {
        driver->Delete();
        throw;
    }

    return driver;
}

void Driver::Initialize()
{
    std::shared_ptr<char> fileContents;
    char* image;

    if (m_address)
    {
        // If address is specified, the driver has already been loaded into memory.
        image = reinterpret_cast<char*>(m_address);
    }
    else
    {
        auto file = Open(m_filePath);
        fileContents.reset(new char[file->GetSize()]);
        image = fileContents.get();
        file->Read(image, file->GetSize());
    }

    // Set up driver information for use by ParseElf.
    ElfInfo elfInfo;
    elfInfo.name = Path::GetFilename(m_filePath);
    elfInfo.image = image;
    elfInfo.type = ElfInfo::Type::Driver;

    /// \todo: This should happen outside the ObjectManager lock.
    // Load the driver and perform dynamic linking.
    Loader::ParseElf(elfInfo);

    // Find known DriverExport functions.
    auto _initFunction = reinterpret_cast<_InitFunction>(elfInfo.GetSymbolAddress("_init"));
    m_addDevice = reinterpret_cast<AddDeviceFunction>(elfInfo.GetSymbolAddress("AddDevice"));
    m_control = reinterpret_cast<ControlFunction>(elfInfo.GetSymbolAddress("Control"));
    auto initializeDriverFunction = reinterpret_cast<InitializeDriverFunction>(
        elfInfo.GetSymbolAddress("InitializeDriver"));

    m_notify = reinterpret_cast<NotifyFunction>(elfInfo.GetSymbolAddress("Notify"));
    m_query = reinterpret_cast<QueryFunction>(elfInfo.GetSymbolAddress("Query"));
    m_read = reinterpret_cast<ReadFunction>(elfInfo.GetSymbolAddress("Read"));
    m_write = reinterpret_cast<WriteFunction>(elfInfo.GetSymbolAddress("Write"));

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

DriverRAII Driver::MakeShared()
{
    Reference();
    return std::shared_ptr<Driver>(this, std::mem_fn(&Driver::Close));
}