#include <desktop.h>
#include <stdio.h>

class Glob
{
public:
	Glob()
	{
		printf("Glob instantiated\n");
	}
};

Glob g;

int main()
{
	try
	{
		//Desktop::GetCurrentTime(0);
	}
	catch (Desktop::Exception& e)
	{
		//printf("Caught exception");
	}
}
