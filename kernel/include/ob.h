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

namespace Kernel
{
	typedef struct
	{
		char name[256];
		unsigned int id;
		unsigned int parentId;
		void (*open)(int);
		void (*control)(int, int, unsigned int, unsigned int, unsigned int, unsigned int);
		unsigned int* data1;
		unsigned int* data2;
		unsigned int* data3;
		unsigned int* data4;
	} ObjectStore;
	
	typedef struct
	{
		void (*open)(int);
		void (*control)(int, int, unsigned int, unsigned int, unsigned int, unsigned int);
	} ObjectHandler;
	
	class Object
	{
	public:
		Object();
		Object(char* path);
		int Open();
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
