#include <exceptions.h>
using namespace Kernel;

AlreadyExistsException::~AlreadyExistsException() throw()
{
}

IncorrectTypeException::~IncorrectTypeException() throw ()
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

OutOfMemoryException::~OutOfMemoryException() throw ()
{
}
