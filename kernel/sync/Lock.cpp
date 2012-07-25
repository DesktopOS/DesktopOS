/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel lock primitive.
*   Desktop Kernel Core Component
**********************************************************/
#include <kernel.h>
using namespace Kernel;


///
/// \brief Acquire lock.
///
/// \param token    : Lock token.
///
Lock::Lock(Token& token)
    : m_token(&token)
{
    ///
    /// \todo Implement scheduler support to wait for lock instead of disabling
    ///       interrupts throughout.
    ///
    Interrupts::Disable();
}

///
/// \brief Release lock.
///
Lock::~Lock()
{
    ///
    /// \todo Implement scheduler support to wait for lock instead of disabling
    ///       interrupts throughout.
    ///
    Interrupts::Enable();
}


///
/// \brief Initialize lock token.
///
Lock::Token::Token()
    : memory(0)
{
}