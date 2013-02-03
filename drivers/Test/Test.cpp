/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel-mode test suite
*   Desktop Core Driver
**********************************************************/
#include <driver.h>
#include <process.h>
#include <sync.h>
#include "Test.h"
using namespace Drivers;
using namespace Kernel;

MutexRAII Test::m_mutex;

//--- Built-in driver support ---//
#define DriverDefaultClass Test
//-------------------------------//


///
/// \brief Driver initialization routine.
///
/// Creates an initial console device.
///
/// \param driver   : Driver object.
///
void Drivers::InitializeDriver(Driver* driver)
{
    DbgPrintf("Starting kernel-mode test suite");

    Test test;
    test.HeapTest();
    test.MutexTest();
}

void Test::HeapTest()
{
    DbgPrintf("Heap test... ");

    for (int i = 0; i < 20000; i++)
    {
        auto a = new char[123];
        auto b = new int[456];
        auto c = new bool[222];
        delete[] b;
        auto d = new short;
        delete[] a;
        auto e = new char[600];
        auto f = new char[8];
        delete[] f;
        delete[] e;
        delete[] c;
        delete d;
    }

    DbgPrintf("DONE");
}

void Test::MutexTest()
{
    DbgPrintf("Mutex test...");

    m_mutex = Mutex::Create();
    auto thread = Thread::Create(&Test::MutexThread);

    for (int i = 0; i < 20000; i++)
    {
        m_mutex->Wait();
        m_mutex->Release();
    }

    thread->Wait();
    DbgPrintf("DONE");
}

void Test::MutexThread()
{
    for (int i = 0; i < 20000; i++)
    {
        m_mutex->Wait();
        m_mutex->Release();
    }
}