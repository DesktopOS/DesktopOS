/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Process and thread creation
*   Desktop Kernel Core Component
**********************************************************/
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
    // Only the initial system process may have an empty path.
    if (path.empty() && ProcessManager::SystemProcess)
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

///
/// \brief Create a thread.
///
/// Responsible for instantiating the thread object and placing it into the
/// object namespace.
///
/// \param address      : Address of starting function.
/// \param flags        : Flags to use during thread creation.
///
/// \return RAII wrapper around the thread.
///
ThreadRAII Kernel::CreateThread(ThreadFunction address, int flags)
{
    if (!address)
	{
		throw InvalidParameterException();
    }

    std::string path("/System/Processes/");
    Process* process = ProcessManager::CurrentProcess;
    if (process)
    {
        path.append(std::to_string(process->GetId()));
    }
    else
    {
        path.append("0");
    }

    path.append("/");
    Thread* newThread = new Thread(address, flags);
    path.append(std::to_string(newThread->GetId()));

    {
        Lock lock(ObjectManager::GlobalLock);
        bool alreadyExists, isDirectory;
        auto token = ObjectManager::ValidatePath(path, &alreadyExists, &isDirectory);
        if (alreadyExists || !isDirectory)
        {
            throw OutOfMemoryException();
        }

        ObjectManager::Add(path, newThread, token);
        return MAKE_THREAD_RAII(newThread);
    }
}