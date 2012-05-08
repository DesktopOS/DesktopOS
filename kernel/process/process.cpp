/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Process object
*   Desktop Kernel Core Component
**********************************************************/
#include <malloc.h>
#include <process.h>
using namespace Kernel;

Lock::Token ProcessManager::GlobalLock;
Process* ProcessManager::CurrentProcess = nullptr;
handle ProcessManager::NextProcessId = 0;
handle ProcessManager::NextThreadId = 0;
unsigned* ProcessManager::SystemPageDir = reinterpret_cast<unsigned*>(0xC0110000);
Process* ProcessManager::SystemProcess = nullptr;


///
/// \brief Initialize the process.
///
/// Initializes the page directory and process ID, and initiates loading the executable.
///
/// \param path         : Full path to executable to launch.
/// \param flags        : Process creation flags.
/// \param args         : Arguments to the process.
///
Process::Process(const std::string& path, int flags, std::vector<std::string>& args)
    : Object(CreateFlags::Directory | CreateFlags::NotPersistent), m_args(args),
    m_priority(Priority::Normal)
{
    {
        Lock lock(ProcessManager::GlobalLock);
        m_id = ProcessManager::NextProcessId++;
    }

    /// \todo Split into arch-specific.
    if (m_id)
    {
        m_virtualPageDir = reinterpret_cast<unsigned*>(memalign(0x1000, 0x1000));
        for (int i = 0; i < 768; i++)
        {
			m_virtualPageDir[i] = 0;
        }
        for (int i = 768; i < 1024; i++)
        {
            m_virtualPageDir[i] = ProcessManager::SystemPageDir[i];
        }

        Load(path);
    }
    else
    {
        m_virtualPageDir = reinterpret_cast<unsigned*>(ProcessManager::SystemPageDir);
        ProcessManager::CurrentProcess = this;
        ProcessManager::SystemProcess = this;
        Reference();
    }

    m_physicalPageDir = reinterpret_cast<unsigned*>(VirtualToPhysical(m_virtualPageDir));
}

///
/// \brief Process destructor.
///
/// Frees the page directory.
///
Process::~Process()
{
    if (m_id)
    {
        free(m_virtualPageDir);
    }
}

///
/// \brief Get the ID of the process.
///
/// \return Process ID.
///
handle Process::GetId()
{
    return m_id;
}

///
/// \brief Get a pointer to the process page directory.
///
/// \param type : Specifies whether to return the physical or virtual address.
///
/// \return Pointer to page directory.
///
unsigned* Process::GetPageDirectory(PageDirectoryType type)
{
    /// \todo Consider arch-specific.
    if (type == PageDirectoryType::Physical)
    {
        return m_physicalPageDir;
    }
    else
    {
        return m_virtualPageDir;
    }
}

///
/// \brief Get process priority.
///
/// \return Process priority.
///
Process::Priority Process::GetPriority()
{
    return m_priority;
}

///
/// \brief Increment a process counter.
///
/// \param type     : Type of counter to increment.
/// \param value    : Value by which to increment the counter.
///
void Process::IncrementCounter(Counter type, size_t value)
{
    Lock lock(m_counterLock);

    switch (type)
    {
    case Counter::Reserved:
        m_counters.Reserved += value;
        break;
    default:
        throw InvalidParameterException();
    }
}

///
/// \brief Determine whether the process is the system process.
///
/// \return true if the process is the system process, false if not.
///
bool Process::IsSystem()
{
	return !m_id;
}

///
/// \brief Load the process executable.
///
/// \param path : Path to executable.
///
void Process::Load(const std::string& path)
{
    /// \todo Implement.
    throw NotImplementedException();
}

///
/// \brief Set process priority.
///
/// \param priority : New process priority.
///
void Process::SetPriority(Priority priority)
{
    m_priority = priority;

    /// \todo Reschedule threads.
    throw NotImplementedException();
}

///
/// \brief Initialize the process counters.
///
Process::Counters::Counters()
    : Reserved(0)
{
}