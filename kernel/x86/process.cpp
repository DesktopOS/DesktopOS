/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Process architecture-specific support (x86)
*   Desktop Kernel Core Component
**********************************************************/
#include <arch.h>
#include <malloc.h>
#include <process.h>
using namespace Kernel;


///
/// \brief Initialize system page directory.
///
void Process::InitializePageDirectory()
{
    if (m_id)
    {
        m_virtualPageDir = reinterpret_cast<unsigned*>(memalign(0x1000, 0x1000));
        for (int i = 0; i < 768; i++)
        {
            m_virtualPageDir[i] = 0;
        }
        for (int i = 768; i < 1024; i++)
        {
            m_virtualPageDir[i] = ArchSpecific::m_kernelPageDir[i];
        }
    }
    else
    {
        m_virtualPageDir = ArchSpecific::m_kernelPageDir;
    }
}