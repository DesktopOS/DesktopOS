/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Atomic operations (x86)
*   Desktop Kernel Core Component
**********************************************************/
#include <kernel.h>
using namespace Kernel;


///
/// \brief Atomically decrement a variable.
///
/// \param var  : Reference to variable to be decremented.
///
/// \return New value of variable.
///
int Kernel::AtomicDecrement(int& var)
{
    return __sync_sub_and_fetch(&var, 1);
}

///
/// \brief Atomically decrement a variable.
///
/// \param var  : Reference to variable to be decremented.
///
/// \return New value of variable.
///
unsigned Kernel::AtomicDecrement(unsigned& var)
{
    return __sync_sub_and_fetch(&var, 1);
}

///
/// \brief Atomically increment a variable.
///
/// \param var  : Reference to variable to be incremented.
///
/// \return New value of variable.
///
int Kernel::AtomicIncrement(int& var)
{
    return __sync_add_and_fetch(&var, 1);
}

///
/// \brief Atomically increment a variable.
///
/// \param var  : Reference to variable to be incremented.
///
/// \return New value of variable.
///
unsigned Kernel::AtomicIncrement(unsigned& var)
{
    return __sync_add_and_fetch(&var, 1);
}