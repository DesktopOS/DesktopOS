/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2008 Andrew Harper
* 
* Algorithms (C++ Standard Library)
* Desktop Core Component
****************************************/

#ifndef DTL_H_132183C
#define DTL_H_132183C

namespace Kernel
{
	template <class T, class Y>
	T ptrfind(T first, T last, const Y& value)
	{
		for (; first != last; ++first)
		{
			if (**first == value)
				return first;
		}
		return last;
	}
}

#endif
