/****************************************
* Muon Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Test suite
* Muon Core Application
****************************************/

#include <desktop.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <list>
using namespace Muon;
using namespace std;

int main(int argc, char* argv[])
{
	printf("Kernel-mode test suite:\n");
	CreateDriver("/Boot Disk/Muon/Drivers/Test");

	printf("User-mode test suite:\n");

	printf("std::list... \n");
	// std::list
	list<int> a;
	list<int> b;

	a.push_back(5);
	a.push_back(10);

	b.push_back(3);

	//b = a;

	printf("Test-suite complete!");
}
