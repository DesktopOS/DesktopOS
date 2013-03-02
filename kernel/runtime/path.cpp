/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Path parsing routines
*   Desktop Kernel Core Component
**********************************************************/
#include <exceptions.h>
#include <runtime.h>
#include <string>
using namespace Kernel;


std::string Path::GetFilename(const std::string& path)
{
    size_t idx = path.find_last_of('/');

    if (idx == std::string::npos)
    {
        return path;
    }
    else if (idx == (path.size() - 1))
    {
        if (path.size() > 1)
        {
            return GetFilename(path.substr(0, idx));
        }
        else
        {
            return std::string("");
        }
    }
    else
    {
        return path.substr(++idx);
    }
}

std::string Path::GetParentPath(const std::string& path)
{
    size_t idx = path.find_last_of('/');

    if (idx == std::string::npos)
    {
        throw InvalidFormatException();
    }
    else
    {
        return path.substr(0, idx);
    }
}