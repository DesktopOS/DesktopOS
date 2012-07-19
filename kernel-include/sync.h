/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Synchronization
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <object.h>

#define MAKE_EVENT_RAII(x) std::shared_ptr<Event>(x, std::mem_fun(&Event::Close));

namespace Kernel
{
    class Event;
    typedef std::shared_ptr<Event> EventRAII;

    class Event : public Object
    {
    public:
        Event(int flags);

        static EventRAII Create(const std::string& name = "",
                                int flags = 0,
                                CreateObjectMode createMode = CreateObjectMode::CreateOnly);
        bool GetStatus();
        void Pulse();
        void SetStatus(bool status);

    private:
        bool m_status;
    };
}