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

    class Uncopyable
    {
    protected:
        Uncopyable() {}
        ~Uncopyable() {}

    private:
        Uncopyable(const Uncopyable&);
        Uncopyable& operator=(const Uncopyable&);
    };

    size_t AlignToBoundaryUp(size_t number, size_t low = 0x1000, size_t high = 0x400000);
    size_t AlignToBoundaryDown(size_t number, size_t boundary = 0x1000);
    unsigned BcdToInteger(unsigned bcd);
    bool ConcatenateString(char* dest, size_t size, const char* src);
    bool CopyString(char* dest, size_t size, const char* src);
    Status ExceptionToStatus(std::exception* e);
    std::string FilenameFromPath(const std::string& path);
    void TerminateHandler();
}