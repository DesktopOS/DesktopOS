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
        ///
        /// \brief Return exception description.
        ///
        /// \return Exception description.
        ///
        const char* what() const throw() override;
    };

    class AlreadyExistsException : public std::exception
    {
    public:
        ///
        /// \brief Return exception description.
        ///
        /// \return Exception description.
        ///
        const char* what() const throw() override;
    };

    class DivideByZeroException : public std::exception
    {
    public:
        ///
        /// \brief Return exception description.
        ///
        /// \return Exception description.
        ///
        const char* what() const throw() override;
    };

    class IncorrectTypeException : public std::exception
    {
    public:
        ///
        /// \brief Return exception description.
        ///
        /// \return Exception description.
        ///
        const char* what() const throw() override;
    };

    class InvalidFormatException : public std::exception
    {
    public:
        ///
        /// \brief Return exception description.
        ///
        /// \return Exception description.
        ///
        const char* what() const throw() override;
    };

    class InvalidOperationException : public std::exception
    {
    public:
        ///
        /// \brief Return exception description.
        ///
        /// \return Exception description.
        ///
        const char* what() const throw() override;
    };

    class InvalidParameterException : public std::exception
    {
    public:
        ///
        /// \brief Return exception description.
        ///
        /// \return Exception description.
        ///
        const char* what() const throw() override;
    };

    class NotADirectoryException : public std::exception
    {
    public:
        ///
        /// \brief Return exception description.
        ///
        /// \return Exception description.
        ///
        const char* what() const throw() override;
    };

    class NotFoundException : public std::exception
    {
    public:
        ///
        /// \brief Return exception description.
        ///
        /// \return Exception description.
        ///
        const char* what() const throw() override;
    };

    class NotImplementedException : public std::exception
    {
    public:
        ///
        /// \brief Return exception description.
        ///
        /// \return Exception description.
        ///
        const char* what() const throw() override;
    };

    class NotReadyException : public std::exception
    {
    public:
        ///
        /// \brief Return exception description.
        ///
        /// \return Exception description.
        ///
        const char* what() const throw() override;
    };

    class ReentrancyException : public std::exception
    {
    public:
        ///
        /// \brief Return exception description.
        ///
        /// \return Exception description.
        ///
        const char* what() const throw() override;
    };

    class OutOfBoundsException : public std::exception
    {
    public:
        ///
        /// \brief Return exception description.
        ///
        /// \return Exception description.
        ///
        const char* what() const throw() override;
    };

    class OutOfMemoryException : public std::exception
    {
    public:
        ///
        /// \brief Return exception description.
        ///
        /// \return Exception description.
        ///
        const char* what() const throw() override;
    };

    class UnresolvedSymbolException : public std::exception
    {
    public:
        ///
        /// \brief Return exception description.
        ///
        /// \return Exception description.
        ///
        const char* what() const throw() override;
    };
}