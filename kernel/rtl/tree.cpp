/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Tree
* Desktop Core Component
****************************************/

#include <rtl.h>
using namespace Kernel;

Tree::Tree()
{
	child = 0;
	sibling = 0;
	parent = 0;
	current = 0;
}

void Tree::AddChild(Tree* node)
{
	node->SetParent(this);
	if (child)
		child->SetSibling(node);
	else
	{
		current = node;
		child = node;
	}
}

void Tree::SetSibling(Tree* node)
{
	if (sibling)
		sibling->SetSibling(node);
	else
		sibling = node;
}

Tree* Tree::GetNextChild()
{
	Tree* ret = current;
	if (current)
		current = current->GetSibling();
	return ret;
}

void Tree::SetParent(Tree* node)
{
	parent = node;
}

void Tree::Reset()
{
	current = child;
}

Tree* Tree::GetSibling()
{
	return sibling;
}
