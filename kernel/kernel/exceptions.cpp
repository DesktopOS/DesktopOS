#include <exceptions.h>
using namespace Kernel;

AlreadyExistsException::~AlreadyExistsException() throw()
{
}

IncorrectTypeException::~IncorrectTypeException() throw ()
{
}

InvalidFormatException::~InvalidFormatException() throw()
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

UnresolvedSymbolException::~UnresolvedSymbolException() throw ()
{
}
