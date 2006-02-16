/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Runtime library
* Desktop Core Component
****************************************/

#ifndef RTL_H_131F133
#define RTL_H_131F133

namespace Kernel
{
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

	class LinkedList
	{
	public:
		LinkedList();
		LinkedList(Item*);
		void AddItem(Item*);
		void Next();
		Item* CurrentItem();
		void RemoveItem();
		void Reset();

		Item* current;
		Item* head;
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

	namespace Runtime
	{
		extern "C"
		{
			void ToString(unsigned int number, char* buffer, unsigned int radix=10, unsigned int padding=0, bool prefix=true);
			int ToInteger(char*);
			bool CompareString(char* str1, char* str2);
			unsigned StringLength(char* str);
			void ToUppercase(char*, char*);
			unsigned Power(unsigned, unsigned);
		}
	}

	extern "C"
	{
		bool RtlConcatenateString(char* dest, const char* src, unsigned size);
		bool RtlCopyString(char* dest, const char* src, unsigned size);
	}
}

#endif
