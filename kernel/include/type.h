/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Primitive type library
* Desktop Core Component
****************************************/

#ifndef TYPE_H_131F125
#define TYPE_H_131F125

namespace Kernel
{
	class Integer
	{
	public:
		Integer(int value=0, int radix=10);
		void SetNumber(int value);
		char* GetNumber();
		void SetBase(int radix);
		int GetBase(void);
	private:
		int number;
		int base;
		char[32] buffer;
	};
}

#endif
