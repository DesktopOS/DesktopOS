/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel lock primitive.
*   Desktop Kernel Core Component
**********************************************************/
#include <kernel.h>
#include <process.h>
#include <sync.h>
using namespace Kernel;


///
/// \brief Acquire lock.
///
/// \param count    : Lock count.
///
Lock::Lock(int& count)
    : m_count(&count), m_token(nullptr)
{
    AtomicIncrement(count);
}

///
/// \brief Acquire lock.
///
/// \param token    : Lock token.
///
Lock::Lock(Token& token)
    : m_token(&token)
{
    bool wait = false;

    //
    // Interrupts must be disabled in this region to prevent another caller
    // from creating a semaphore at the same time as this caller.
    //
    {
        DisabledInterruptsRegion dir;
        if (m_token->m_mutex)
        {
            wait = true;
        }
        else if (m_token->m_owner == ProcessManager::CurrentThread)
        {
            // The lock is owned by this thread, and no mutex exists.
            m_token->m_count++;
        }
        else if (m_token->m_owner)
        {
            //
            // The lock has been acquired by a different thread, and the lock
            // has never been under contention.
            //
            m_token->m_mutex = Mutex::Create();
            m_token->m_owner->Reference();
            m_token->m_mutex->SetOwner(MAKE_THREAD_RAII(m_token->m_owner), m_token->m_count);
            wait = true;
        }
        else
        {
            //
            // There is no lock owner, and the lock has never been under
            // contention.
            //
            ProcessManager::CurrentThread->Reference();
            m_token->m_owner = ProcessManager::CurrentThread;
            m_token->m_count = 1;
        }
    }

    // If there is a mutex, acquire it.
    if (wait)
    {
        m_token->m_mutex->Wait();
    }
}

///
/// \brief Release lock.
///
Lock::~Lock()
{
    if (m_token)
    {
        bool release = false;
        {
            DisabledInterruptsRegion dir;
            if (m_token->m_mutex)
            {
                release = true;
            }
            else if (!(--m_token->m_count))
            {
                if (m_token->m_owner)
                {
                    m_token->m_owner->Close();
                    m_token->m_owner = nullptr;
                }
            }
        }

        if (release)
        {
            m_token->m_mutex->Release();
        }
    }
    else
    {
        AtomicDecrement(*m_count);

        if (Scheduler::m_missedSwitch)
        {
            Scheduler::Yield();
        }
    }
}


///
/// \brief Initialize lock token.
///
Lock::Token::Token()
    : m_count(0), m_owner(nullptr)
{
}

///
/// \brief Destroy lock token.
///
Lock::Token::~Token()
{
    if (m_owner)
    {
        m_owner->Close();
    }
}