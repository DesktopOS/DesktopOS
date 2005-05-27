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
	class ListItem
	{
	public:
		ListItem* next;
		ListItem* prev;
	};

	class CircularLinkedList
	{
	public:
		CircularLinkedList();
		CircularLinkedList(ListItem*);
		void AddItem(ListItem*);
		ListItem* NextItem();
		ListItem* CurrentItem();
		void RemoveItem();
	private:
		ListItem* current;
	};

	class LinkedList
	{
	public:
		LinkedList();
		LinkedList(ListItem*);
		void AddItem(ListItem*);
		void Next();
		ListItem* CurrentItem();
		void RemoveItem();
		void Reset();
	private:
		ListItem* current;
		ListItem* head;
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

	class QueueItem
	{
	public:
		QueueItem* next;
	};

	class Item : public QueueItem
	{
	public:
		Item(unsigned value);
		unsigned value;
	};

	class Queue
	{
	public:
		Queue();
		void Enqueue(QueueItem*);
		QueueItem* Dequeue();
		void QueueFront(QueueItem*);
		void FindAndDequeue(QueueItem*);
		bool IsEmpty();
	private:
		QueueItem* head;
		QueueItem* last;
	};

	namespace Runtime
	{
		extern "C"
		{
			void ToString(unsigned int number, char* buffer, unsigned int radix=10, unsigned int padding=0, bool prefix=true);
			int ToInteger(char*);
			void CopyString(char*, char*);
			bool CompareString(char* str1, char* str2);
			void ConcatenateString(char* str1, char* str2);
			unsigned StringLength(char* str);
			void ToUppercase(char*, char*);
			unsigned Power(unsigned, unsigned);
		}
	}
}

#endif
