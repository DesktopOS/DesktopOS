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
#include <graphics.h>
#include <string.h>
#include <ctype.h>
using namespace Desktop;

void func(fileoffset test);

int main(int argc, char* argv[])
{
	Object* c = Open("/System/Devices/Console");
	c->Write(".");
	c->Write("a is lower!!!");
	int a = isupper('c');
	if (a < 0) {
		srand(1);
	} else {
		srand(2);
	}
	c->Write("a is lower222");
	int b = isupper('D');
	int d = a + b;
	if (isupper('a')) {
		//Debug("test");
		c->Write("a is upper");
	} else {
		Debug("lol");
		c->Write("a is lower");
	}
	
	if (isupper('B')) {
		c->Write("B is upper");
	} else {
		c->Write("B is lower");
	}
}
