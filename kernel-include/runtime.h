/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Runtime library
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <const.h>
#include <string>

#define COUNTOF(x)  (sizeof(x) / sizeof(x[0]))

namespace Kernel
{
    using Desktop::Status;

    class CompareVoidPtr
    {
    public:
        bool operator() (void* const p1, void* const p2) const;
    };

    class Item
    {
    public:
        Item* next;
        Item* prev;
    };

    class GenericItem : public Item
    {
    public:
        GenericItem(unsigned value);
        unsigned value;
    };

    class Tree
    {
    public:
        Tree();
        ~Tree();
        void AddChild(Tree*);
        void SetSibling(Tree*);
        Tree* GetSibling();
        void SetParent(Tree*);
        Tree* GetChild();
        Tree* GetParent();

        Tree* parent;
        Tree* child;
        Tree* sibling;
    };

    class TreeIterator
    {
    public:
        TreeIterator(Tree*);
        void Reset();
        Tree* GetNextChild(bool loop = false);
        void SetParent(Tree*);
    private:
        Tree* current;
        Tree* parent;
    };

    class Uncopyable
    {
    protected:
        Uncopyable() {}
        ~Uncopyable() {}

    private:
        Uncopyable(const Uncopyable&);
        Uncopyable& operator=(const Uncopyable&);
    };

    Status ExceptionToStatus(std::exception* e);
    std::string FilenameFromPath(const std::string& path);
    void ToString(unsigned int number, char* buffer, int radix=10, int padding=0, bool prefix=true);
    int ToInteger(char*);
    bool CompareString(const char* str1, const char* str2);
    void ToUppercase(char* dest, const char* src);
    unsigned Power(unsigned, unsigned);
    unsigned Align(unsigned number, unsigned boundary);
    unsigned AlignToBoundaryDown(unsigned number, unsigned low = 0x1000, unsigned high = 0x400000);
    size_t AlignToBoundaryUp(size_t number, size_t low = 0x1000, size_t high = 0x400000);
    unsigned BCDtoInteger(unsigned bcd);
    bool ConcatenateString(char* dest, const char* src, unsigned size);
    bool CopyString(char* dest, const char* src, unsigned size);
    int StringLength(const char* str);
    void TerminateHandler();
    char* ToLowercase(char* dest, const char* src);
}