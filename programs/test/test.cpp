/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Test
* Desktop Core Application
****************************************/

#include <desktop.h>
#include <list>
using namespace Desktop;
using namespace std;

/*class Obj
{
public:
	static Obj* o;
	Obj() {Debug("Obj()");}
	Obj(char* name) {Debug("Obj(char*)"); o = this; CopyString(this->name, name, 64);}
	void GetName(char* name) {CopyString(name, this->name, 64);}
private:
	char name[64];
};

Obj& GetObj();

Obj& GetObj()
{
	return *(Obj::o);
}*/

int main()
{
	/*Object* c = Open("/System/Devices/Console");
	list<Obj> a;
	Obj& x = *(new Obj("/System"));
	Obj& y = *(new Obj("/System/Devices"));
	a.push_back(x);
	a.push_back(y);
	a.push_back(GetObj());
	char buf[64];

	list<Obj>::iterator itr;
	for (itr = a.begin(); itr != a.end(); ++itr)
	{
		(*itr).GetName(buf);
		c->Write(buf);
		c->Write("\n");
	}*/
}
