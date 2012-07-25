/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   System call support
*   Desktop Kernel Core Component
**********************************************************/
#include <syscall.h>
using namespace Kernel;


///
/// \brief System call entry point.
///
/// \param call         : Call to handle.
/// \param parameter    : Parameters for call.
///
/// \return Status code.
///
Status SystemCalls::Handler(int call, void* parameters)
{
    /// \todo Implement.
    return Status::Success;
}