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
	typedef struct
	{
		char name[256];
		unsigned int id;
		unsigned int parentId;
		int (*open)(int);
		int (*control)(int, int, ...);
		int (*write)(int, char*);
		unsigned int* data1;
		unsigned int* data2;
		unsigned int* data3;
		unsigned int* data4;
	} ObjectStore;
	
	typedef struct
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
	};
	
	namespace Ob
	{
		int CreateDirectory(char* path, ObjectHandler handler);
		int ChangeDirectory(char* path);
		int ParsePath(char* name, char* buffer);
		void Initialize();
	}
}

#endif
