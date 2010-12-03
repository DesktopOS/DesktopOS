/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Runtime library
* Desktop Core Component
****************************************/

#ifndef RTL_H_131F133
#define RTL_H_131F133

#include <const.h>
#include <string>

namespace Kernel
{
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

	class Queue
	{
	public:
		Queue();
		void Enqueue(Item*);
		Item* Dequeue();
		void QueueFront(Item*);
		void FindAndDequeue(Item*);
		bool IsEmpty();
	private:
		Item* head;
		Item* last;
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
	unsigned AlignToBoundaryUp(unsigned number, unsigned low = 0x1000, unsigned high = 0x400000);
	unsigned BCDtoInteger(unsigned bcd);
	bool ConcatenateString(char* dest, const char* src, unsigned size);
	bool CopyString(char* dest, const char* src, unsigned size);
	int StringLength(const char* str);
	char* ToLowercase(char* dest, const char* src);
}

#endif
