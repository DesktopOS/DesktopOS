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

CircularLinkedList::CircularLinkedList(ListItem* item)
{
	item->next = item;
	item->prev = item;
	current = item;
}

CircularLinkedList::CircularLinkedList()
{
	current = 0;
}

void CircularLinkedList::AddItem(ListItem* item)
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

ListItem* CircularLinkedList::NextItem()
{
	current = current->next;
	return current;
}

ListItem* CircularLinkedList::CurrentItem()
{
	return current;
}

void CircularLinkedList::RemoveItem()
{
	current->prev->next = current->next;
	current->next->prev = current->prev;
}

LinkedList::LinkedList(ListItem* item)
{
	item->next = 0;
	item->prev = 0;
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

ListItem* LinkedList::CurrentItem()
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
