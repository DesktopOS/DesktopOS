/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Exceptions
* Desktop Core Component
****************************************/

#include <exception>
#include <string>

#ifndef EXCEPTIONS_H_1328D06
#define EXCEPTIONS_H_1328D06

namespace Kernel
{
	class NotADirectoryException : public std::exception
	{
	public:
		NotADirectoryException() {}
		virtual ~NotADirectoryException() throw();
	};

	class NotFoundException : public std::exception
	{
	public:
		NotFoundException() {}
		virtual ~NotFoundException() throw();
	};
}

#endif
