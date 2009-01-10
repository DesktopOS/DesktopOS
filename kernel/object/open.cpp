#include <object.h>
#include <process.h>
using namespace Kernel;

File* Kernel::OpenFile(const char* name, int mode, int flags)
{
	Object* object = Open(name);
	if (object) {
		if (flags & FILE_CREATE_ONLY) {
			SET_RETURN(STATUS_ALREADY_EXISTS);
		}
	} else {
		if (flags & FILE_OPEN_ONLY) {
			SET_RETURN(STATUS_NOT_FOUND);
		}

		object = new Object(name);
		if (!object) {
			return 0;
		}
	}

	File* newFile = new File(object, mode, flags);
	GetCurrentProcess()->handles[newFile->GetHandle()] = newFile;
	return newFile;
}

int Kernel::SysOpenFile(const char* name, int mode, int flags, int* type)
{
	File* file = OpenFile(name, mode, flags);
	if (!file) {
		return GetError();
	}

	*type = file->GetObject()->type;
	return file->GetHandle();
}
