/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Exception handlers
*   Desktop Kernel Core Component
**********************************************************/
#include <exceptions.h>
#include <kernel.h>
using namespace Kernel;


void ExceptionHandlers::Breakpoint()
{
    /// \todo Hook up debugger breakpoint support.
}

void ExceptionHandlers::DivideByZero()
{
    throw DivideByZeroException();
}

void ExceptionHandlers::Fatal()
{
    Panic("A fatal error has occured");
}

void ExceptionHandlers::InvalidOperation()
{
    throw InvalidOperationException();
}