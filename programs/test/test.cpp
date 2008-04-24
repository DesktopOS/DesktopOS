/* scanf example */
#include <desktop.h>
#include <stdio.h>
#include <map>
using namespace Desktop;

int main ()
{
	std::map <int, char> grade_list;
	grade_list[7] = 'A';
	if(grade_list.find(3) == grade_list.end())
	{
	    printf("Tim is not in the map!");
	}
	if(grade_list.find(7) == grade_list.end())
		{
		    printf("A is not in the map!");
		}
}
