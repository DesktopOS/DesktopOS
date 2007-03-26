/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Display version information
* Desktop Core Application
****************************************/

#include <desktop.h>
#include <stdio.h>
using namespace Desktop;

int main()
{
	Version ver;
	GetVersion(&ver);

	puts("Desktop Operating System\n");
	printf("Version %u.%u.%u", ver.major, ver.minor, ver.subminor);
	
	if (ver.betaStatus < VERSION_BETA_1)
		puts(" Alpha");
	else if (ver.betaStatus < VERSION_FINAL)
		puts(" Beta");
	puts("\nCopyright (C)2003-2007 Andrew Harper\n\n");
}
