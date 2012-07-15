/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Synchronization
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <exceptions.h>
#include <object.h>

namespace Kernel
{
    class Event : public Object
    {
    public:
        Event(const char* name, bool wait = false, bool status = 0);
        bool GetStatus();
        void Pulse();
        void SetStatus(bool status);

        bool status;
    };

    class Semaphore : public Object
    {
    public:
        Semaphore();
        Semaphore(const char* name, bool wait = false, int signaled = 1);

        int signaled;
    };

    Event* CreateEvent(const std::string& name = "",
                       int flags = 0,
                       CreateObjectMode createMode = CreateObjectMode::CreateOnly,
                       bool status = false);

    Semaphore* CreateSemaphore(const std::string& name = "",
                               int flags = 0,
                               CreateObjectMode createMode = CreateObjectMode::CreateOnly,
                               int signaled = 1);
}