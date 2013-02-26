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


const char* AccessViolationException::what() const throw()
{
    return "An invalid memory access was attempted";
}

const char* AlreadyExistsException::what() const throw()
{
    return "The specified object already exists";
}

const char* DivideByZeroException::what() const throw()
{
    return "Division by zero";
}

const char* IncorrectTypeException::what() const throw()
{
    return "The specified type is incorrect";
}

const char* InvalidFormatException::what() const throw()
{
    return "The format is invalid";
}

const char* InvalidOperationException::what() const throw()
{
    return "An invalid operation was attempted";
}

const char* InvalidParameterException::what() const throw()
{
    return "One or more parameters was invalid";
}

const char* NotADirectoryException::what() const throw()
{
    return "The specified object is not a directory";
}

const char* NotFoundException::what() const throw()
{
    return "The specified object was not found";
}

const char* NotImplementedException::what() const throw()
{
    return "The specified operation is not implemented";
}

const char* NotReadyException::what() const throw()
{
    return "The specified operation cannot yet be performed";
}

const char* ReentrancyException::what() const throw()
{
    return "An attempt was made to enter a non-reentrant lock reentrantly";
}

const char* OutOfBoundsException::what() const throw()
{
    return "The request was out of bounds";
}

const char* OutOfMemoryException::what() const throw()
{
    return "There was no memory available to satisfy the request";
}

const char* UnresolvedSymbolException::what() const throw()
{
    return "The referenced symbol was not found";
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
    static int tried_throw = 0;
    try
    {
        if (!tried_throw++)
        {
            throw;
        }
    }
    catch (const std::exception& e)
    {
        Panic(e.what());
    }

    Panic("An unexpected exception has occurred");
}