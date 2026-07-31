/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process object
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/process.h>

namespace Desktop::Kernel
{

    std::atomic<unsigned> NextId(0);
    static Process *SystemProcess;

    Process::Process(unsigned id, const std::string &path, std::vector<std::string> &args)
        : Object("/System/Processes/" + std::to_string(id),
                 InternalFlags::Directory | InternalFlags::WaitableNotify),
          m_args(args), m_id(id), m_priority(Priority::Normal)
    {
        if (id)
        {
            Load(path);
        }
        else
        {
            CurrentPcb()->CurrentProcess = this;
            SystemProcess = this;
            Reference();
        }

        InitializationComplete();
    }

    Process::~Process()
    {
    }

    ProcessRef Process::Create(const std::string &path, std::vector<std::string> args)
    {
        //
        // Only the initial system process may have an empty path.
        //
        if (path.empty() && SystemProcess)
        {
            throw InvalidParameterException();
        }

        return (new Process(NextId++, path, args))->MakeShared<Process>();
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

    void Process::SetPriority(Priority priority)
    {
        m_priority = priority;

        /// \todo Reschedule threads.
        throw NotImplementedException();
    }
}
