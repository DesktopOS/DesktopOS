/* scanf example */
#include <desktop.h>
#include <stdio.h>
using namespace Desktop;

int main ()
{
	Object* obj = Open("/Boot Disk/Files/web.xml");
	char c;
	obj->Read(&c, 1);
	putchar(c);
	obj->Read(&c, 1);
	putchar(c);
	obj->Read(&c, 1);
	putchar(c);
	obj->Read(&c, 1);
	putchar(c);
	
	obj->Seek(0, SEEK_BEGINNING);
	obj->Read(&c, 1);
		putchar(c);
		obj->Read(&c, 1);
		putchar(c);
		obj->Read(&c, 1);
		putchar(c);
		obj->Read(&c, 1);
		putchar(c);
}
