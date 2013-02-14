/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel-mode test suite
*   Desktop Core Driver
**********************************************************/
#pragma once
#include <object.h>

namespace Drivers
{
    class Test
    {
    public:
        void AttributeTest();
        void EventTest();
        void HeapTest();
        void MutexTest();
        static void EventThread(void* context);
        static void MutexThread(void* context);

    private:
        static Kernel::MutexRAII m_mutex;
    };
}