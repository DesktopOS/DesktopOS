#include <runtime.h>
#include <string>
using namespace Kernel;
using namespace std;

std::string Kernel::FilenameFromPath(const std::string& path)
{
	size_t idx = path.find_last_of('/');

	if (idx == string::npos)
	{
		return path;
	}
	else if (idx == (path.size() - 1))
	{
		if (path.size() > 1)
		{
			return FilenameFromPath(path.substr(0, idx));
		}
		else
		{
			return string("");
		}
	}
	else
	{
		return path.substr(++idx);
	}
}
