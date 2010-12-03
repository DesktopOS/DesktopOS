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
	class AlreadyExistsException : public std::exception
	{
	public:
		AlreadyExistsException() {}
		virtual ~AlreadyExistsException() throw();
	};

	class IncorrectTypeException : public std::exception
	{
	public:
		IncorrectTypeException() {}
		virtual ~IncorrectTypeException() throw();
	};

	class InvalidFormatException : public std::exception
	{
	public:
		InvalidFormatException() {}
		virtual ~InvalidFormatException() throw();
	};

	class InvalidParameterException : public std::exception
	{
	public:
		InvalidParameterException() {}
		virtual ~InvalidParameterException() throw();
	};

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
		const char* what() const throw() { return "A file or other object was not found"; }
	};

	class OutOfMemoryException : public std::exception
	{
	public:
		OutOfMemoryException() {}
		virtual ~OutOfMemoryException() throw();
	};

	class UnresolvedSymbolException : public std::exception
	{
	public:
		UnresolvedSymbolException() {}
		virtual ~UnresolvedSymbolException() throw ();
	};
}

#endif
