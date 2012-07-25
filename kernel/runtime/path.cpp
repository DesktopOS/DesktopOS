/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Path parsing routines
*   Desktop Kernel Core Component
**********************************************************/
#include <runtime.h>
#include <string>
using namespace Kernel;


///
/// \brief Retrieve the filename from a path.
///
/// \param path : Path to parse.
///
/// \return Filename.
///
std::string Kernel::FilenameFromPath(const std::string& path)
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
            return FilenameFromPath(path.substr(0, idx));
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