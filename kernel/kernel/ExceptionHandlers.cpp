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


///
/// \brief Breakpoint exception handler.
///
/// Called as a result of a software breakpoint instruction. No action is
/// currently performed.
///
void ExceptionHandlers::Breakpoint()
{
    /// \todo Hook up debugger breakpoint support.
}

///
/// \brief Divide by zero exception handler.
///
/// \throw DivideByZeroException    : Always thrown.
///
void ExceptionHandlers::DivideByZero()
{
    throw DivideByZeroException();
}

///
/// \brief Fatal error exception handler.
///
/// Called as a result of an unrecoverable fault. Initiates a kernel panic.
///
void ExceptionHandlers::Fatal()
{
    Panic("A fatal error has occured");
}

///
/// \brief Invalid operation exception handler.
///
/// Called when an invalid operation or instruction takes place.
///
/// \throw InvalidOperationException    : Always thrown.
///
void ExceptionHandlers::InvalidOperation()
{
    throw InvalidOperationException();
}