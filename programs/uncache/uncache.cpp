/****************************************
* Muon Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Reset cache
* Muon Core Application
****************************************/

#include <desktop.h>
using namespace Muon;

int main()
{
	Device* cache = (Device*)Open("/System/Devices/Layered/Cache");
	cache->Control(CACHE_RESET);
}
