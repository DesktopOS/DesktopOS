/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Process object
*   Desktop Kernel Core Component
**********************************************************/
#include <cstdlib>
#include <exceptions.h>
#include <memory.h>
#include <process.h>
using namespace Kernel;

Lock::Standard ProcessManager::GlobalLock;
Process* ProcessManager::CurrentProcess = nullptr;
std::atomic<handle> ProcessManager::NextProcessId(0);
std::atomic<handle> ProcessManager::NextThreadId(0);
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
    : Object(CreateObjectFlags::Directory | CreateObjectFlags::NotPersistent), m_args(args),
    m_priority(Priority::Normal)
{
    {
        Lock lock(ProcessManager::GlobalLock);
        m_id = ProcessManager::NextProcessId++;
    }

    InitializePageDirectory();
    m_physicalPageDir = reinterpret_cast<volatile unsigned*>(
                            Memory::VirtualToPhysical(m_virtualPageDir));

    if (m_id)
    {
        Load(path);
    }
    else
    {
        ProcessManager::CurrentProcess = this;
        ProcessManager::SystemProcess = this;
        Reference();
    }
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
        free(const_cast<unsigned int*>(m_virtualPageDir));
    }
}

///
/// \brief Create a process.
///
/// Responsible for instantiating the process object and placing it into the
/// object namespace.
///
/// \param path     : Full path to executable to launch.
/// \param flags    : Flags to pass to the process constructor.
/// \param args     : Arguments to the process.
///
/// \throw InvalidParameterException    : The path is empty.
/// \throw OutOfMemoryException         : The process could not be placed into
///                                       the object namespace.
///
/// \return RAII wrapper around the process.
///
ProcessRAII Process::Create(const std::string& path,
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
        return newProcess->MakeShared();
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
volatile unsigned* Process::GetPageDirectory(PageDirectoryType type)
{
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
/// \throw InvalidParameterException    : The counter type is invalid.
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
/// \throw NotImplementedException  : Always thrown.
///
void Process::Load(const std::string& path)
{
    /// \todo Implement.
    throw NotImplementedException();
}

ProcessRAII Process::MakeShared()
{
    Reference();
    return std::shared_ptr<Process>(this, std::mem_fn(&Process::Close));
}

///
/// \brief Set process priority.
///
/// \param priority : New process priority.
///
/// \throw NotImplementedException  : Always thrown.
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