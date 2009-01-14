#include <stdio.h>

class Exception {};
class Ex2 {};

class Glob
{
public:
	Glob()
	{
		printf("Glob instantiated\n");
	}
};

Glob g;

void failure()
{
	throw Exception();
}

int main()
{
	try
	{
		failure();
	}
	catch (Exception e)
	{
		printf("Caught exception");
	}
}
