/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Linked list
* Desktop Core Component
****************************************/

#include <rtl.h>
using namespace Kernel;

LinkedList::LinkedList(ListItem* item)
{
	item->next = item;
	item->prev = item;
	current = item;
}

LinkedList::LinkedList()
{
	current = 0;
}

void LinkedList::AddItem(ListItem* item)
{
	if (!current)
	{
		item->next = item;
		item->prev = item;
		current = item;
	}
	else
	{
		item->next = current->next;
		item->prev = current;
		current->next = item;
		if (current->prev == current)
			current->prev = item;
	}
}

ListItem* LinkedList::NextItem()
{
	current = current->next;
	return current;
}

ListItem* LinkedList::CurrentItem()
{
	return current;
}

void LinkedList::RemoveItem()
{
	current->prev->next = current->next;
	current->next->prev = current->prev;
}
