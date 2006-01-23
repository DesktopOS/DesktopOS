/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Linked list
* Desktop Core Component
****************************************/

#include <rtl.h>
using namespace Kernel;

LinkedList::LinkedList(Item* item)
{
	item->next = 0;
	item->prev = 0;
	current = item;
	head = item;
}

LinkedList::LinkedList()
{
	current = 0;
	head = 0;
}

void LinkedList::AddItem(Item* item)
{
	if (!current)
	{
		item->next = 0;
		item->prev = 0;
		current = item;
		head = item;
	}
	else
	{
		item->next = current->next;
		item->prev = current;
		current->next = item;
	}
}

void LinkedList::Next()
{
	if (current)
		current = current->next;
}

Item* LinkedList::CurrentItem()
{
	return current;
}

void LinkedList::RemoveItem()
{
	if (head == current)
	{
		if (current->next)
		{
			head = current->next;
			current = current->next;
		}
		else
		{
			head = current = 0;
		}
	}
	else
	{
		if (current->prev)
			current->prev->next = current->next;
		if (current->next)
			current->next->prev = current->prev;
		current = current->next;
	}
}

void LinkedList::Reset()
{
	current = head;
}
