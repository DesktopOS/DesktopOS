/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel-mode test suite
*   Desktop Core Driver
**********************************************************/
#include <driver.h>
#include "Test.h"
using namespace Drivers;
using namespace Kernel;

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
    auto console = Open("/System/Devices/Console");
    console->Write("Starting kernel-mode test suite\n");

    Test test(console);
    test.HeapTest();
}

Test::Test(ObjectRAII console)
    : m_console(console)
{
}

void Test::HeapTest()
{
    m_console->Write("\nHeap test... ");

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

    m_console->Write("DONE");
}