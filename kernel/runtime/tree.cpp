/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Tree
* Desktop Core Component
****************************************/

#include <runtime.h>
using namespace Kernel;

Tree::Tree()
{
	child = 0;
	sibling = 0;
	parent = 0;
}

Tree::~Tree()
{
	if (parent && parent->child == this)
		parent->child = sibling;
	else if (parent)
	{
		TreeIterator d(parent);
		Tree* obj;
		while ((obj = d.GetNextChild()))
		{
            if (obj->sibling == this)
			{
				obj->sibling = sibling;
				break;
			}
		}
	}
}

void Tree::AddChild(Tree* node)
{
	node->SetParent(this);
	if (child)
		child->SetSibling(node);
	else
		child = node;
}

void Tree::SetSibling(Tree* node)
{
	if (sibling)
		sibling->SetSibling(node);
	else
		sibling = node;
}

Tree* Tree::GetSibling()
{
	return sibling;
}

Tree* Tree::GetParent()
{
	return parent;
}

Tree* Tree::GetChild()
{
	return child;
}

void Tree::SetParent(Tree* node)
{
	parent = node;
}

TreeIterator::TreeIterator(Tree* node)
{
	parent = node;
	if (node)
		current = node->GetChild();
	else
		current = 0;
}

Tree* TreeIterator::GetNextChild(bool loop)
{
	if (!current && loop)
		current = parent->GetChild();
	Tree* ret = current;
	if (current)
		current = current->GetSibling();
	return ret;
}

void TreeIterator::Reset()
{
	current = parent->GetChild();
}

void TreeIterator::SetParent(Tree* node)
{
	parent = node;
	current = node->GetChild();
}
