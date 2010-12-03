#include <exceptions.h>
#include <runtime.h>
using namespace Kernel;

Status Kernel::ExceptionToStatus(std::exception* e)
{
	if (dynamic_cast<AlreadyExistsException*>(e))
	{
		return STATUS_ALREADY_EXISTS;
	}
	if (dynamic_cast<IncorrectTypeException*>(e))
	{
		return STATUS_INCORRECT_TYPE;
	}
	if (dynamic_cast<InvalidFormatException*>(e))
	{
		return STATUS_INVALID_FORMAT;
	}
	if (dynamic_cast<InvalidParameterException*>(e))
	{
		return STATUS_INVALID_PARAMETER;
	}
	if (dynamic_cast<NotADirectoryException*>(e))
	{
		return STATUS_NOT_A_DIRECTORY;
	}
	if (dynamic_cast<NotFoundException*>(e))
	{
		return STATUS_NOT_FOUND;
	}
	if (dynamic_cast<OutOfMemoryException*>(e))
	{
		return STATUS_OUT_OF_MEMORY;
	}
	if (dynamic_cast<UnresolvedSymbolException*>(e))
	{
		return STATUS_UNRESOLVED_SYMBOL;
	}
	return STATUS_UNKNOWN;
}
