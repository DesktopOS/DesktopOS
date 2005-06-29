/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Object iterator
* Desktop Core Component
****************************************/

#include <ob.h>
using namespace Kernel;

ObjectIterator::ObjectIterator(Object* node)
{
	parent = node;
	if (node)
		current = (Object*)node->GetChild();
	else
		current = 0;
}

Object* ObjectIterator::GetNextChild(bool loop)
{
	if (!current && loop)
		current = (Object*)parent->GetChild();
	Object* ret = current;
	if (current)
		current = (Object*)current->GetSibling();
	return ret;
}

void ObjectIterator::Reset()
{
	current = (Object*)parent->GetChild();
}

void ObjectIterator::SetParent(Object* node)
{
	parent = node;
	current = (Object*)node->GetChild();
}
