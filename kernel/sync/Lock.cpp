/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2012 Andrew Harper
*
* Kernel lock primitive
* Desktop Core Component
****************************************/
#include <kernel.h>
#include <sync.h>
using namespace Kernel;

Lock::Lock(Token& token)
    : m_token(&token)
{
    /// \todo Implement scheduler support to wait for lock instead of disabling
    ///       interrupts throughout.
    DisableInterrupts();
}

Lock::~Lock()
{
    /// \todo Implement scheduler support to wait for lock instead of disabling
    ///       interrupts throughout.
    EnableInterrupts();
}


Lock::Token::Token()
    : memory(0)
{
}