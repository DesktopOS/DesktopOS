/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Exceptions
*   Desktop Kernel Core Component
**********************************************************/
#include <exceptions.h>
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