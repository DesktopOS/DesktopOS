/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Process object
*   Muon Kernel Core Component
**********************************************************/
#include <private/process.h>

namespace Muon::Kernel {

static std::atomic<unsigned> NextId;
static Process *SystemProcess;


Process::Process(const std::string &path, unsigned flags, std::vector<std::string> &args)
    : Object(CreateObjectFlags::Directory | CreateObjectFlags::NotPersistent), m_args(args),
    m_priority(Priority::Normal)
{
    m_id = NextId++;

    if (m_id)
    {
        Load(path);
    }
    else
    {
        CurrentPcb()->CurrentProcess = this;
        SystemProcess = this;
        Reference();
    }
}


Process::~Process()
{
}


ProcessRef Process::Create(const std::string &path,
                           unsigned flags,
                           std::vector<std::string> args)
{
    //
    // Only the initial system process may have an empty path.
    //
    if (path.empty() && SystemProcess)
    {
        throw InvalidParameterException();
    }

    auto newProcess = new Process(path, flags, args);
    std::string fullPath("/System/Processes/");
    fullPath.append(std::to_string(newProcess->GetId()));

    {
        Lock::Region lock(NamespaceLock);
        bool alreadyExists;
        bool isDirectory;
        auto container = ValidatePath(fullPath, &alreadyExists, &isDirectory);
        if (alreadyExists || !isDirectory)
        {
            throw OutOfMemoryException();
        }

        AddToNamespace(fullPath, newProcess, container);
        return newProcess->MakeShared();
    }
}


unsigned Process::GetId()
{
    return m_id;
}


Process::Priority Process::GetPriority()
{
    return m_priority;
}


bool Process::IsSystem()
{
    return !m_id;
}


void Process::Load(const std::string &path)
{
    throw NotImplementedException();
}


ProcessRef Process::MakeShared()
{
    Reference();
    return std::shared_ptr<Process>(this, std::mem_fn(&Process::Close));
}


void Process::SetPriority(Priority priority)
{
    m_priority = priority;

    /// \todo Reschedule threads.
    throw NotImplementedException();
}
}
