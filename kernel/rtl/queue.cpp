/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Queue
* Desktop Core Component
****************************************/

#include <rtl.h>
using namespace Kernel;

Queue::Queue()
{
	head = 0;
	last = 0;
}

void Queue::Enqueue(QueueItem* item)
{
	item->next = 0;
	if (last)
	{
        last->next = item;
		last = item;
	}
	else
	{
		head = item;
		last = item;
	}
}

QueueItem* Queue::Dequeue()
{
	QueueItem* ret = head;
	if (head == last)
		last = 0;
	if (head)
		head = head->next;
	return ret;
}

void Queue::QueueFront(QueueItem* item)
{
	item->next = head;
	head = item;
	if (!last)
		last = item;
}

bool Queue::IsEmpty()
{
	return head==0;
}

void Queue::FindAndDequeue(QueueItem* item)
{
	Queue* queue = new Queue();
	QueueItem* temp;
	while (!IsEmpty())
	{
		temp = Dequeue();
		if (temp != item)
			queue->Enqueue(temp);
	}
	while (!queue->IsEmpty())
		Enqueue(queue->Dequeue());
	delete queue;
}
