#include <exceptions.h>
using namespace Kernel;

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
