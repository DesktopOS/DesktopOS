/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Test program
* Desktop Core Application
****************************************/

#include <desktop.h>
#include <stdio.h>
#include <stdlib.h>
using namespace Desktop;

int main(int argc, char* argv[])
{
	Object obj("/del");
	obj.Delete();
	obj.Close();
}
