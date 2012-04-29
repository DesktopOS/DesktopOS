/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Object iterator
* Desktop Core Component
****************************************/

#include <object.h>
using namespace Kernel;

ObjectIterator::ObjectIterator(Object* node)
{
	/*parent = node;
	index = 0;
	if (node && !node->query)
		current = (Object*)node->GetChild();
	else
		current = 0;*/
}

Object* ObjectIterator::GetNextChild(bool loop)
{
	/*Object* ret = current;

	if (parent->query)
	{
		if (SUCCESS(parent->query->Query(parent, QUERY_GET_NEXT_CHILD, &ret, index, 0))) {
			index++;
		}
	}
	else
	{
		if (!current && loop)
			current = (Object*)parent->GetChild();
		if (current)
			current = (Object*)current->GetSibling();
	}

	return ret;*/
}

void ObjectIterator::Reset()
{
	/*current = (Object*)parent->GetChild();
	index = 0;*/
}

void ObjectIterator::SetParent(Object* node)
{
	/*parent = node;
	current = (Object*)node->GetChild();*/
}

/*bool ObjectIterator::operator==(const ObjectIterator& roi)
{
	return handle == roi.handle;
}*/
