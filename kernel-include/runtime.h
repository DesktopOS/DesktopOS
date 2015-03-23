/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Runtime library
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <const.h>
#include <string>

#define COUNTOF(x)  (sizeof(x) / sizeof(x[0]))

namespace Kernel
{
    using namespace Desktop;

    namespace Path
    {
        ///
        /// \brief Retrieve the filename from a path.
        ///
        /// \param path : Path to parse.
        ///
        /// \return Filename.
        ///
        std::string GetFilename(const std::string& path);

        ///
        /// \brief Retrieve the path to the parent.
        ///
        /// \param path : Path to parse.
        ///
        /// \throw InvalidFormatException   : The path has an invalid format.
        ///
        /// \return Path to parent.
        ///
        std::string GetParentPath(const std::string& path);
    }

    template <class T = void*> T AddPtr(void* ptr, size_t offset)
    {
        return reinterpret_cast<T>(reinterpret_cast<size_t>(ptr) + offset);
    }

    size_t AlignToBoundaryUp(size_t number, unsigned boundary = 0x1000);
    size_t AlignToBoundaryDown(size_t number, unsigned boundary = 0x1000);
    unsigned BcdToInteger(unsigned bcd);
    bool ConcatenateString(char* dest, size_t size, const char* src);
    bool CopyString(char* dest, size_t size, const char* src);
    Status ExceptionToStatus(std::exception* e);
    bool IsPowerOf2(unsigned number);
    void TerminateHandler();
}