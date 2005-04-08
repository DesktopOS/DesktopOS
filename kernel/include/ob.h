/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Object manager
* Desktop Core Component
****************************************/

#ifndef OB_H_131F182
#define OB_H_131F182

#include <rtl.h>
#include <const.h>

/*typedef char * va_list;

#define va_rounded_size(type) \
(((sizeof (type) + sizeof (int) - 1) / sizeof (int)) * sizeof (int))

#define va_start(ap, v) \
((void) (ap = (va_list) &v + va_rounded_size (v)))

#define va_arg(ap, type) \
(ap += va_rounded_size (type), *((type *)(ap - va_rounded_size (type)))) 

#define va_end(ap) ((void) (ap = 0))*/

namespace Kernel
{
	class Object : public Tree, public ListItem
	{
	public:
		Object();
		Object(char*);
		Status Create();
		Status Wait();
		char* GetName();
		Status SetName(char*);
		unsigned GetID();
		virtual Object* Query(char*);
		Status Write(char*);
		Status Read(char*);
	protected:
		unsigned id;
		char name[256];
		ObjectType type;
	};
	
	namespace Ob
	{
		Object* ChangeDirectory(char* path);
		Object* ParsePath(char* name, char* buffer, bool query = false);
		void Initialize();
		Object* Search(char* name, Object* dir = 0);
		Object* Open(char*);
		Status Delete(Object*);
	}
}

#endif
