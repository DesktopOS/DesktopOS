/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Driver database
*   Desktop Kernel Core Component
**********************************************************/
#include <io.h>
#include <json/elements.h>
#include <json/reader.h>
using namespace Kernel;


void DriverDatabase::Initialize()
{
}

void DriverDatabase::ParseConfiguration(const char* configuration)
{
    json::Object document;
    //std::istringstream text(configuration);
    //json::Reader::Read(document, text);
}