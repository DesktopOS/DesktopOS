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

namespace Kernel
{
	typedef struct
	{
		char name[256];
		unsigned int id;
		unsigned int parentId;
		void (*open)(int);
		int (*control)(int, int, unsigned, unsigned, unsigned, int (*param4)(int, int, unsigned, unsigned, unsigned));
		unsigned int* data1;
		unsigned int* data2;
		unsigned int* data3;
		int (*data4)(int, int, unsigned, unsigned, unsigned);
	} ObjectStore;
	
	typedef struct
	{
		void (*open)(int);
		int (*control)(int, int, unsigned int, unsigned int, unsigned int, int (*param4)(int, int, unsigned, unsigned, unsigned));
	} ObjectHandler;
	
	class Object
	{
	public:
		Object();
		Object(char* path);
		int Open();
		int Write(char* text);
		int AssociateHandler(ObjectHandler handler);
		int Control(int, unsigned = 0, unsigned = 0, unsigned = 0, int (*param4)(int, int, unsigned, unsigned, unsigned) = 0);
	private:
		char* path;
		int id;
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
