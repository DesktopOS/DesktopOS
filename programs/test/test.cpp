/*#include <desktop.h>
#include <stdio.h>
#include <tree.h>
#include <string>*/
//using namespace Desktop;

/*class Test
{
	std::string str;
public:
	Test() {}
	~Test() {printf("deleting\n");}
	explicit Test(std::string s) : str(s) {}

	void set(std::string s) { str = s; }
	std::string get() const { return str; }
};

class TestPtr
{
	Test* ptr;
	std::string name;
public:
	TestPtr(Test* t) : ptr(t) {}
	TestPtr(const char* c) : ptr(0), name(c) {}
	Test* operator->() const { return ptr; }
	Test& operator*() const { return *ptr; }

	std::string getName() const
	{
		if (ptr)
		{
			return ptr->get();
		}
		else
		{
			return name;
		}
	}
};

bool operator<(const TestPtr& a, const TestPtr& b)
{
	return (a.getName()) < (b.getName());
}
*/
int main()
{
	/*tcl::tree<TestPtr> tree(new Test("root"));
	typedef tcl::tree<TestPtr>::iterator TreeItr;
	TreeItr itr = tree.insert(new Test("xylophone"));
	tree.insert(new Test("apple"));
	tree.insert(new Test("banana"));
	itr.node()->insert(new Test("piano"));
	itr.node()->insert(new Test("organ"));
	itr.node()->insert(new Test("pear"));

	for (tcl::tree<TestPtr>::pre_order_iterator i = tree.pre_order_begin(); i != tree.pre_order_end(); ++i)
	{
		printf("%s\n", (*i)->get().c_str());
	}

	TreeItr i = itr.node()->find("piano");
	if (i != itr.node()->end())
	{
		printf("Found it! - %s\n", (*i)->get().c_str());
	}*/
}
