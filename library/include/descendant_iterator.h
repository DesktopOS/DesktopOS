/*******************************************************************************
Tree Container Library: Generic container library to store data in tree-like structures.
Copyright (c) 2006  Mitchel Haas

This software is provided 'as-is', without any express or implied warranty. 
In no event will the author be held liable for any damages arising from 
the use of this software.

Permission is granted to anyone to use this software for any purpose, 
including commercial applications, and to alter it and redistribute it freely, 
subject to the following restrictions:

1.  The origin of this software must not be misrepresented; 
you must not claim that you wrote the original software. 
If you use this software in a product, an acknowledgment in the product 
documentation would be appreciated but is not required.

2.  Altered source versions must be plainly marked as such, 
and must not be misrepresented as being the original software.

3.  The above copyright notice and this permission notice may not be removed 
or altered from any source distribution.

For complete documentation on this library, see http://www.datasoftsolutions.net
Email questions, comments or suggestions to mhaas@datasoftsolutions.net
*******************************************************************************/
#pragma once
#include "child_iterator.h"
#include <set>
#include <stack>
#include <queue>
#include <algorithm>

namespace tcl 
{
  template<typename T, typename U, typename V, typename W, typename X, typename Y, typename Z> class pre_order_descendant_iterator;
  template<typename T, typename U, typename V, typename W, typename X, typename Y, typename Z> class post_order_descendant_iterator;
  template<typename T, typename U, typename V, typename W, typename X, typename Y, typename Z> class level_order_descendant_iterator;
  template<typename T, typename U> class tree;
  template<typename T, typename U> class multitree;
  template<typename T, typename U, typename V> class unique_tree;
}


/************************************************************************/
/* pre_order_descendant_iterator                                        */
/************************************************************************/

template<typename stored_type, typename tree_type, typename tree_pointer_type, typename container_type, typename base_iterator_type, typename pointer_type, typename reference_type>
class tcl::pre_order_descendant_iterator 
#if defined(_MSC_VER) && _MSC_VER < 1300
  : public std::iterator<std::bidirectional_iterator_tag, stored_type>
#else
  : public std::iterator<std::bidirectional_iterator_tag, stored_type, ptrdiff_t, pointer_type, reference_type>
#endif
{
public:
  // constructors/destructor
  pre_order_descendant_iterator() : pTop_node(0), at_top(false) {}
  // conversion constructor for const_iterator, copy constructor for iterator
  pre_order_descendant_iterator(const pre_order_descendant_iterator<stored_type, tree_type, tree_type*, container_type, typename tree_type::iterator, stored_type*, stored_type&>& src) : it(src.it), pTop_node(src.pTop_node), at_top(src.at_top) 
  { 
    std::stack<typename tree_type::iterator> s(src.node_stack); 
    std::stack<typename tree_type::iterator> temp;  
    while (!s.empty()) { temp.push(s.top()); s.pop(); } 
    while (!temp.empty()) { node_stack.push(temp.top()); temp.pop(); } 
  }
  virtual ~pre_order_descendant_iterator() {}
  //  assignment operator will be compiler generated correctly
private:
  explicit pre_order_descendant_iterator(tree_pointer_type pCalled_node, bool beg) : it(beg ? pCalled_node->begin() : pCalled_node->end()), pTop_node(pCalled_node), at_top(beg) {}

public:
  // overloaded operators
  pre_order_descendant_iterator& operator ++(); 
  pre_order_descendant_iterator operator ++(int) { pre_order_descendant_iterator old(*this); ++*this; return old;}
  pre_order_descendant_iterator& operator --();
  pre_order_descendant_iterator operator --(int) { pre_order_descendant_iterator old(*this); --*this; return old;}

  // public interface
  reference_type operator*() const { return  at_top ? *pTop_node->get() : it.operator *();}
  pointer_type operator->() const { return at_top ? pTop_node->get() : it.operator ->();}
  tree_pointer_type node() const { return at_top ? pTop_node : it.node();}
  base_iterator_type base() const { return it; }
  

  // comparison operators
  bool operator == (const pre_order_descendant_iterator<stored_type, tree_type, const tree_type*, container_type, typename tree_type::const_iterator, const stored_type*, const stored_type&>& rhs) const { return it == rhs.it && at_top == rhs.at_top; }
  bool operator != (const pre_order_descendant_iterator<stored_type, tree_type, const tree_type*, container_type, typename tree_type::const_iterator, const stored_type*, const stored_type&>& rhs) const { return !(*this == rhs); }

private:
  // data
  base_iterator_type it;
  std::stack<base_iterator_type> node_stack;   
  tree_pointer_type pTop_node;
  typename container_type::const_reverse_iterator rit;
  bool at_top;

  // friends
  #if defined(_MSC_VER) && _MSC_VER < 1300
    typedef tree_type tr_type;
    friend typename tr_type;
    friend class sequential_tree<stored_type>;
  #else
    template<typename T, typename U> friend class tree;
    template<typename T, typename U> friend class multitree;
    template<typename T, typename U, typename V> friend class unique_tree;
    template<typename T> friend class sequential_tree;
  #endif
    friend class pre_order_descendant_iterator<stored_type, tree_type, const tree_type*, container_type, typename tree_type::const_iterator, const stored_type*, const stored_type&>;
    friend class pre_order_descendant_iterator<stored_type, tree_type, tree_type*, container_type, typename tree_type::iterator, stored_type*, stored_type&>;
};


/************************************************************************/
/* post_order_descendant_iterator                                       */
/************************************************************************/

template<typename stored_type, typename tree_type, typename tree_pointer_type, typename container_type, typename base_iterator_type, typename pointer_type, typename reference_type>
class tcl::post_order_descendant_iterator 
#if defined(_MSC_VER) && _MSC_VER < 1300
  : public std::iterator<std::bidirectional_iterator_tag, stored_type>
#else
  : public std::iterator<std::bidirectional_iterator_tag, stored_type, ptrdiff_t, pointer_type, reference_type>
#endif
{
public:
  // constructors/destructor
  post_order_descendant_iterator() : pTop_node(0) {}
  virtual ~post_order_descendant_iterator() {}
  // conversion constructor for const_iterator, copy constructor for iterator
  post_order_descendant_iterator(const post_order_descendant_iterator<stored_type, tree_type, tree_type*, container_type, typename tree_type::iterator, stored_type*, stored_type&>& src) : it(src.it), pTop_node(src.pTop_node), at_top(src.at_top) 
  { 
    std::stack<typename tree_type::iterator> s(src.node_stack); 
    std::stack<typename tree_type::iterator> temp;  
    while (!s.empty()) { temp.push(s.top()); s.pop(); } 
    while (!temp.empty()) { node_stack.push(temp.top()); temp.pop(); } 
  }
  // assignment operator will be compiler generated correctly
private:
  explicit post_order_descendant_iterator(tree_pointer_type pCalled_node, bool beg); 

public:
  // overloaded operators
  post_order_descendant_iterator& operator ++(); 
  post_order_descendant_iterator operator ++(int) { post_order_descendant_iterator old(*this); ++*this; return old;}
  post_order_descendant_iterator& operator --(); 
  post_order_descendant_iterator operator --(int) { post_order_descendant_iterator old(*this); --*this; return old;}

  // public interface
  reference_type operator*() const { return at_top ? *pTop_node->get() : it.operator *();}
  pointer_type operator->() const { return at_top ? pTop_node->get() : it.operator ->();}
  tree_pointer_type node() const { return at_top ? pTop_node : it.node();}
  base_iterator_type base() const { return it; }

  // comparison operators
  bool operator == (const post_order_descendant_iterator<stored_type, tree_type, const tree_type*, container_type, typename tree_type::const_iterator, const stored_type*, const stored_type&>& rhs) const { return it == rhs.it && at_top == rhs.at_top; }
  bool operator != (const post_order_descendant_iterator<stored_type, tree_type, const tree_type*, container_type, typename tree_type::const_iterator, const stored_type*, const stored_type&>& rhs) const { return !(*this == rhs); }

private:
  // data
  std::stack<base_iterator_type> node_stack;   
  base_iterator_type it;
  tree_pointer_type pTop_node;
  typename container_type::const_reverse_iterator rit;
  bool at_top;

  // friends
  #if defined(_MSC_VER) && _MSC_VER < 1300
    friend class sequential_tree<stored_type>;
    typedef tree_type tr_type;
    friend typename tr_type;
  #else
    template<typename T> friend class sequential_tree;
    template<typename T, typename U> friend class tree;
    template<typename T, typename U> friend class multitree;
    template<typename T, typename U, typename V> friend class unique_tree;
  #endif
  friend class post_order_descendant_iterator<stored_type, tree_type, const tree_type*, container_type, typename tree_type::const_iterator, const stored_type*, const stored_type&>;
  friend class post_order_descendant_iterator<stored_type, tree_type, tree_type*, container_type, typename tree_type::iterator, stored_type*, stored_type&>;
};


/************************************************************************/
/* level_order_descendant_iterator                                      */
/************************************************************************/

template<typename stored_type, typename tree_type, typename tree_pointer_type, typename container_type, typename base_iterator_type, typename pointer_type, typename reference_type>
class tcl::level_order_descendant_iterator 
#if defined(_MSC_VER) && _MSC_VER < 1300
  : public std::iterator<std::forward_iterator_tag, stored_type>
#else
  : public std::iterator<std::forward_iterator_tag, stored_type, ptrdiff_t, pointer_type, reference_type>
#endif
{
public:
  // constructors/destructor
  level_order_descendant_iterator() : pTop_node(0), at_top(false) {}
  // conversion constructor for const_iterator, copy constructor for iterator
  level_order_descendant_iterator(const level_order_descendant_iterator<stored_type, tree_type, tree_type*, container_type, typename tree_type::iterator, stored_type*, stored_type&>& src) : it(src.it), pTop_node(src.pTop_node), at_top(src.at_top) { std::queue<typename tree_type::iterator> temp(src.node_queue); while (!temp.empty()) {node_queue.push(temp.front()); temp.pop();} }
  virtual ~level_order_descendant_iterator() {}
  // copy constructor, and assignment operator will be compiler generated correctly
protected:
  explicit level_order_descendant_iterator(tree_pointer_type pCalled_node, bool beg) : it(beg ? pCalled_node->begin() : pCalled_node->end()), pTop_node(pCalled_node), at_top(beg) {}

public:
  // overloaded operators
  level_order_descendant_iterator& operator ++();
  level_order_descendant_iterator operator ++(int) { level_order_descendant_iterator old(*this); ++*this; return old;}

  // public interface
  reference_type operator*() const { return at_top ? *pTop_node->get() : it.operator *();}
  pointer_type operator->() const { return at_top ? pTop_node->get() : it.operator ->();}
  tree_pointer_type node() const { return at_top ? pTop_node : it.node();}
  base_iterator_type base() const { return it; }

  // comparison operators
  bool operator == (const level_order_descendant_iterator<stored_type, tree_type, const tree_type*, container_type, typename tree_type::const_iterator, const stored_type*, const stored_type&>& rhs) const { return it == rhs.it && at_top == rhs.at_top; }
  bool operator != (const level_order_descendant_iterator<stored_type, tree_type, const tree_type*, container_type, typename tree_type::const_iterator, const stored_type*, const stored_type&>& rhs) const { return !(*this == rhs); }

private:
  // data
  base_iterator_type it;
  std::queue<base_iterator_type> node_queue;
  tree_pointer_type pTop_node;
  bool at_top;

  // friends
  #if defined(_MSC_VER) && _MSC_VER < 1300
    typedef tree_type tr_type;
    friend typename tr_type;
    friend class sequential_tree<stored_type>;
  #else
    template<typename T, typename U> friend class tree;
    template<typename T, typename U> friend class multitree;
    template<typename T, typename U, typename V> friend class unique_tree;
    template<typename T> friend class sequential_tree;
  #endif
  friend class level_order_descendant_iterator<stored_type, tree_type, const tree_type*, container_type, typename tree_type::const_iterator, const stored_type*, const stored_type&>;
  friend class level_order_descendant_iterator<stored_type, tree_type, tree_type*, container_type, typename tree_type::iterator, stored_type*, stored_type&>;
};


#include "descendant_iterator.inl"
