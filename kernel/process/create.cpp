/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) Andrew Harper
*
* Object open and create
* Desktop Core Component
****************************************/
#include <exceptions.h>
#include <object.h>
#include <process.h>
using namespace Kernel;

extern Process* psSystemProcess;

///
/// \brief Create a process.
///
/// Responsible for instantiating the process object and placing it into the
/// object namespace.
///
/// \param path         : Full path to executable to launch.
/// \param flags        : Flags to pass to the process constructor.
/// \param args         : Arguments to the process.
///
/// \return RAII wrapper around the process.
///
ProcessRAII Kernel::CreateProcess(
    const std::string& path,
    int flags,
    std::vector<std::string> args)
{
    if (path.empty() && psSystemProcess)
	{
		throw InvalidParameterException();
    }

    Process* newProcess = new Process(path, flags, args);
    std::string fullPath("/System/Processes/");
    fullPath.append(std::to_string(newProcess->GetId()));

    {
        Lock lock(ObjectManager::GlobalLock);
        bool alreadyExists, isDirectory;
        auto token = ObjectManager::ValidatePath(fullPath, &alreadyExists, &isDirectory);
        if (alreadyExists || !isDirectory)
        {
            throw OutOfMemoryException();
        }

        ObjectManager::Add(fullPath, newProcess, token);
        return MAKE_PROCESS_RAII(newProcess);
    }
}