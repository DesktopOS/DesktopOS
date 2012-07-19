#include <exceptions.h>
#include <kernel.h>
#include <runtime.h>
using namespace Kernel;

///
/// \brief Empty function to be used for setting breakpoints.
///
void Kernel::Breakpoint()
{
}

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
    catch (std::exception& e)
    {
        Panic(e.what());
    }

    Panic("An unexpected exception has occurred");
}