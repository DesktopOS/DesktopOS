/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Exceptions
*   Desktop Kernel Core Component
**********************************************************/
#include <const.h>
#include <exceptions.h>
#include <kernel.h>
using namespace Kernel;


AccessViolationException::~AccessViolationException() throw()
{
}

AlreadyExistsException::~AlreadyExistsException() throw()
{
}

DivideByZeroException::~DivideByZeroException() throw()
{
}

IncorrectTypeException::~IncorrectTypeException() throw ()
{
}

InvalidFormatException::~InvalidFormatException() throw()
{
}

InvalidOperationException::~InvalidOperationException() throw()
{
}

InvalidParameterException::~InvalidParameterException() throw()
{
}

NotADirectoryException::~NotADirectoryException() throw()
{
}

NotFoundException::~NotFoundException() throw()
{
}

NotImplementedException::~NotImplementedException() throw()
{
}

OutOfBoundsException::~OutOfBoundsException() throw ()
{
}

OutOfMemoryException::~OutOfMemoryException() throw ()
{
}

UnresolvedSymbolException::~UnresolvedSymbolException() throw ()
{
}

///
/// \brief Convert an exception to a status code.
///
/// \return Status code representing the exception.
///
Status Kernel::ExceptionToStatus(std::exception* e)
{
    if (dynamic_cast<AlreadyExistsException*>(e))
    {
        return Status::AlreadyExists;
    }
    if (dynamic_cast<IncorrectTypeException*>(e))
    {
        return Status::IncorrectType;
    }
    if (dynamic_cast<InvalidFormatException*>(e))
    {
        return Status::InvalidFormat;
    }
    if (dynamic_cast<InvalidParameterException*>(e))
    {
        return Status::InvalidParameter;
    }
    if (dynamic_cast<NotADirectoryException*>(e))
    {
        return Status::NotADirectory;
    }
    if (dynamic_cast<NotFoundException*>(e))
    {
        return Status::NotFound;
    }
    if (dynamic_cast<NotImplementedException*>(e))
    {
        return Status::NotImplemented;
    }
    if (dynamic_cast<OutOfBoundsException*>(e))
    {
        return Status::OutOfBounds;
    }
    if (dynamic_cast<OutOfMemoryException*>(e))
    {
        return Status::OutOfMemory;
    }
    if (dynamic_cast<UnresolvedSymbolException*>(e))
    {
        return Status::UnresolvedSymbol;
    }

    return Status::Unexpected;
}

///
/// \brief Unhandled exception handler.
///
/// Initiates a kernel panic.
///
void Kernel::TerminateHandler()
{
    /*static int tried_throw = 0;
    try
    {
        if (!tried_throw++)
        {
            throw;
        }
    }
    catch (std::exception& e)
    {
        Panic(e.what());
    }*/

    Panic("An unexpected exception has occurred");
}