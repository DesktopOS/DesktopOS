/****************************************
* Muon Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
* 
* Display version information
* Muon Core Application
****************************************/

#include <desktop.h>
#include <stdio.h>
using namespace Muon;

int main()
{
	Version ver;
	GetVersion(&ver);

	puts("\nMuon Operating System");
	printf("Version %u.%u.%u", ver.major, ver.minor, ver.subminor);
	
	if (ver.betaStatus < VERSION_BETA_1)
		puts(" Alpha");
	else if (ver.betaStatus < VERSION_FINAL)
		puts(" Beta");
	puts("Copyright (C)2003-2011 Andrew Harper\n\n");
}
