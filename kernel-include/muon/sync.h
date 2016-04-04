/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Synchronization support
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <atomic>
#include <string>
#include <muon/object.h>
#include <muon/syncbase.h>
#include <muon/types.h>

namespace Muon::Kernel
{
    class Semaphore;
    typedef boost::intrusive_ptr<Semaphore> SemaphoreRef;

    class ExportType Semaphore : public Object
    {
    public:
        Export static SemaphoreRef Create(int initialCount,
                                          int maxCount,
                                          const std::string &path = "",
                                          CreateFlags flags = CreateFlags::None);

        Export int Release(int count = 1);
        Export bool TryWait() override;
        Export void Wait() override;

    private:
        Semaphore(int initialCount, int maxCount, const std::string &path, CreateFlags flags);

        std::atomic<int> m_count;
        int m_maxCount;
    };
}
