/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Runtime library
* Desktop Core Component
****************************************/

#ifndef RTL_H_131F133
#define RTL_H_131F133

namespace Kernel
{
	namespace Rtl
	{
		void ToString(unsigned int number, char* buffer, unsigned int radix=10, unsigned int padding=0, bool prefix=true);
		void CopyString(char* src, char* dest);
		bool CompareString(char* str1, char* str2);
		void ConcatenateString(char* str1, char* str2);
	}
}

#endif
