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
DriverDefaultInitialize;
//-------------------------------//

void Test::InitializeDriver(DriverRAII driver)
{
    DbgPrintf("Starting kernel-mode test suite");

    Test test;
    test.AttributeTest();
    test.EventTest();
    test.HeapTest();
    test.MutexTest();
}

void Test::AttributeTest()
{
    DbgPrintf("Attribute test...");
    auto object = Object::Create();

    try
    {
        object->GetAttribute<long long>("Not present");
        DbgPrintf("FAILED: Not present attribute should throw");
    }
    catch (NotFoundException)
    {
    }

    try
    {
        object->GetAttribute<void *>("Not present");
        DbgPrintf("FAILED: Invalid type attribute should throw");
    }
    catch (IncorrectTypeException)
    {
    }

    object->SetAttribute("Test", 1234);
    if (object->GetAttribute<long long>("Test") != 1234)
    {
        DbgPrintf("FAILED: Attribute retrieval");
    }
}

void Test::EventTest()
{
    DbgPrintf("Event test...");
    auto event = Event::Create();
    event->SetStatus(false);
    Thread::Create(&EventThread, 0, event.get());
    event->Wait();
}

void Test::EventThread(void *context)
{
    auto event = reinterpret_cast<Event *>(context);
    Scheduler::Yield();
    event->SetStatus(true);
}

void Test::HeapTest()
{
    DbgPrintf("Heap test...");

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
}

void Test::MutexThread(void *context)
{
    for (int i = 0; i < 20000; i++)
    {
        m_mutex->Wait();
        m_mutex->Release();
    }
}