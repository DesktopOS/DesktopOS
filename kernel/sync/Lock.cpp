/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel lock primitive
*   Desktop Kernel Core Component
**********************************************************/
#include <kernel.h>
#include <process.h>
#include <sync.h>
using namespace Kernel;

void Lock::AcquireExclusive(ReaderWriter &token)
{
    do
    {
        {
            DisabledInterruptsRegion dir;

            if (token.m_owner == ProcessManager::CurrentThread)
            {
                // The lock is already owned exclusively by this thread.
                ++token.m_exclusiveCount;
            }
            else if (!token.m_exclusiveCount && !token.m_sharedCount)
            {
                // The lock is available.
                ++token.m_exclusiveCount;
            }
            else if (!token.m_event)
            {
                //
                // The lock has been acquired exclusively by another thread, and has never been
                // under contention.
                //
                auto event = Event::Create();
                event->Reference();
                token.m_event = event.get();
            }
        }

        //
        // Wait for the event. Once signalled, there is no guarantee that this thread will be the
        // first to grab the lock, so retry the acquisition logic.
        //
        token.m_event->Wait();

    } while (true);
}

void Lock::AcquireShared(ReaderWriter &token)
{
    do
    {
        {
            DisabledInterruptsRegion dir;

            if (!token.m_exclusiveCount)
            {
                // The lock is not exclusively held, so it is safe to acquire shared.
                ++token.m_sharedCount;
                return;
            }
            else if (token.m_owner == ProcessManager::CurrentThread)
            {
                // The lock is already owned exclusively by this thread.
                throw InvalidOperationException();
            }
            else if (!token.m_event)
            {
                //
                // The lock has been acquired exclusively by another thread, and has never been
                // under contention.
                //
                auto event = Event::Create();
                event->Reference();
                token.m_event = event.get();
            }
        }

        //
        // Wait for the event. Once signalled, there is no guarantee that this thread will be the
        // first to grab the lock, so retry the acquisition logic.
        //
        token.m_event->Wait();

    } while (true);
}

void Lock::Release(ReaderWriter &token)
{
    {
        DisabledInterruptsRegion dir;

        if (token.m_exclusiveCount)
        {
            // We are releasing an exclusive lock.
            if (token.m_owner != ProcessManager::CurrentThread)
            {
                throw InvalidOperationException();
            }

            --token.m_exclusiveCount;

            if (!token.m_exclusiveCount)
            {
                if (token.m_owner)
                {
                    token.m_owner->Close();
                }

                token.m_owner = nullptr;
            }
        }
        else if (token.m_sharedCount)
        {
            // We are releasing a shared lock.
            --token.m_sharedCount;
        }
        else
        {
            // The lock was not held.
            throw InvalidOperationException();
        }
    }

    if (!token.m_exclusiveCount && !token.m_sharedCount && token.m_event)
    {
        // Wake up to one waiter.
        token.m_event->Pulse();
    }
}

Lock::Lock(NonReentrant& token)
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
        else if (ProcessManager::CurrentThread &&
                 (m_token->m_owner == ProcessManager::CurrentThread))
        {
            throw ReentrancyException();
        }
        else if (m_token->m_owner)
        {
            //
            // The lock has been acquired by a different thread, and the lock
            // has never been under contention.
            //
            m_token->m_mutex = Mutex::Create("", Mutex::Flags::NonReentrant);
            m_token->m_owner->Reference();
            m_token->m_mutex->SetOwner(m_token->m_owner->MakeShared(), m_token->m_count);
            wait = true;
        }
        else
        {
            //
            // There is no lock owner, and the lock has never been under
            // contention.
            //
            if (ProcessManager::CurrentThread)
            {
                ProcessManager::CurrentThread->Reference();
            }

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

Lock::Lock(Standard& token)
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
            m_token->m_mutex->SetOwner(m_token->m_owner->MakeShared(), m_token->m_count);
            wait = true;
        }
        else
        {
            //
            // There is no lock owner, and the lock has never been under
            // contention.
            //
            if (ProcessManager::CurrentThread)
            {
                ProcessManager::CurrentThread->Reference();
            }
            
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

Lock::~Lock()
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
            //
            // Check for owner. If this is executing before the system init thread kicks off,
            // there will be no owner.
            //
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

Lock::Standard::Standard()
    : m_count(0), m_mutex(nullptr), m_owner(nullptr)
{
}

Lock::Standard::~Standard()
{
    if (m_owner)
    {
        m_owner->Close();
    }
}