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
#define OB_WRITE -1000

typedef char * va_list;

#define va_rounded_size(type) \
(((sizeof (type) + sizeof (int) - 1) / sizeof (int)) * sizeof (int))

#define va_start(ap, v) \
((void) (ap = (va_list) &v + va_rounded_size (v)))

#define va_arg(ap, type) \
(ap += va_rounded_size (type), *((type *)(ap - va_rounded_size (type)))) 

#define va_end(ap) ((void) (ap = 0))

namespace Kernel
{
	/*class ObjectType
	{
	public:
		Status Create();
	private:
		char name[256];
	};*/

	class Object : public Tree, public ListItem
	{
	public:
		Object();
		Object(char*);
		Status Create();
		Status Wait();
		char* GetName();
	private:
		unsigned id;
		char name[256];
		bool wait;
	};
		
		/*int (*open)(int);
		int (*control)(int, int, ...);
		int (*write)(int, char*);
		unsigned int* data1;
		unsigned int* data2;
		unsigned int* data3;
		unsigned int* data4;
	};
	
	/*typedef struct
	{
		int (*open)(int);
		int (*control)(int, int, ...);
		int (*write)(int, char*);
	} ObjectHandler;
	
	class Object
	{
	public:
		Object();
		Object(char* path, bool action = true);
		int Create();
		int Open();
		int Write(char* text);
		int AssociateHandler(ObjectHandler handler);
		int Control(int, ...);
	private:
		char* path;
		int id;
		int (*open)(int);
		int (*control)(int, int, ...);
		int (*write)(int, char*);
		static void defaultOpen(int);
		static int defaultControl(int, int, unsigned int*, unsigned int*);
	};*/
	
	namespace Ob
	{
		Object* ChangeDirectory(char* path);
		Object* ParsePath(char* name, char* buffer);
		void Initialize();
		Object* Search(char* name, Object* dir = 0);
		Object* Open(char*);
	}
}

#endif
