/* scanf example */
#include <desktop.h>
#include <stdio.h>
#include <tree.h>
using namespace Desktop;

int main ()
{
	tcl::tree<int> inttree(0);
	tcl::tree<int>::iterator itr = inttree.insert(1);
	inttree.insert(3);
	inttree.insert(5);
	itr.node()->insert(9);
	itr.node()->insert(8);
	itr.node()->insert(7);
	
	for (tcl::tree<int>::pre_order_iterator i = inttree.pre_order_begin(); i != inttree.pre_order_end(); ++i) {
		printf("%d\n", *i);
	}
}
