/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Exceptions
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <exception>

namespace Kernel
{
    class AccessViolationException : public std::exception
    {
    public:
        AccessViolationException() {}
        virtual ~AccessViolationException() throw();
        const char* what() const throw() { return "An invalid memory access was attempted"; }
    };

    class AlreadyExistsException : public std::exception
    {
    public:
        AlreadyExistsException() {}
        virtual ~AlreadyExistsException() throw();
        const char* what() const throw() { return "The specified object already exists"; }
    };

    class DivideByZeroException : public std::exception
    {
    public:
        DivideByZeroException() {}
        virtual ~DivideByZeroException() throw();
        const char* what() const throw() { return "Division by zero"; }
    };

    class IncorrectTypeException : public std::exception
    {
    public:
        IncorrectTypeException() {}
        virtual ~IncorrectTypeException() throw();
        const char* what() const throw() { return "The supplied type was incorrect"; }
    };

    class InvalidFormatException : public std::exception
    {
    public:
        InvalidFormatException() {}
        virtual ~InvalidFormatException() throw();
        const char* what() const throw() { return "The format is invalid"; }
    };

    class InvalidOperationException : public std::exception
    {
    public:
        InvalidOperationException() {}
        virtual ~InvalidOperationException() throw();
        const char* what() const throw() { return "An invalid operation was attempted"; }
    };

    class InvalidParameterException : public std::exception
    {
    public:
        InvalidParameterException() {}
        virtual ~InvalidParameterException() throw();
        const char* what() const throw() { return "One or more parameters was invalid"; }
    };

    class NotADirectoryException : public std::exception
    {
    public:
        NotADirectoryException() {}
        virtual ~NotADirectoryException() throw();
        const char* what() const throw() { return "The specified object is not a directory"; }
    };

    class NotFoundException : public std::exception
    {
    public:
        NotFoundException() {}
        virtual ~NotFoundException() throw();
        const char* what() const throw() { return "The specified object was not found"; }
    };

    class NotImplementedException : public std::exception
    {
    public:
        NotImplementedException() {}
        virtual ~NotImplementedException() throw();
        const char* what() const throw() { return "The specified operation is not implemented"; }
    };

    class OutOfBoundsException : public std::exception
    {
    public:
        OutOfBoundsException() {}
        virtual ~OutOfBoundsException() throw();
        const char* what() const throw() { return "The request was out of bounds"; }
    };

    class OutOfMemoryException : public std::exception
    {
    public:
        OutOfMemoryException() {}
        virtual ~OutOfMemoryException() throw();
        const char* what() const throw() { return "There was no memory available to satisfy the request"; }
    };

    class UnresolvedSymbolException : public std::exception
    {
    public:
        UnresolvedSymbolException() {}
        virtual ~UnresolvedSymbolException() throw ();
        const char* what() const throw() { return "The referenced symbol was not found"; }
    };
}