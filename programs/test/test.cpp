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
		Muon::GetCurrentTime(0);
	}
	catch (Muon::Exception& e)
	{
		printf("Caught exception");
	}
}
