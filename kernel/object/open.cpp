#include <exceptions.h>
#include <object.h>
#include <process.h>
using namespace Kernel;

extern Object *obRoot;


Object* Kernel::CreateObject(const std::string& name, int flags, CreateObjectMode createMode)
{
	if (name == "")
	{
		if (createMode == OPEN_ONLY)
			throw NotFoundException();
		if (createMode != CREATE_ONLY && createMode != OPEN_OR_CREATE)
			throw InvalidParameterException();
		return new Object(0, flags);
	}

	Object* object = Open(name.c_str());
	if (createMode == OPEN_OR_CREATE)
	{
		if (object)
			return object;
		return new Object(name.c_str(), flags);
	}
	else if (createMode == CREATE_ONLY)
	{
		if (object)
			throw AlreadyExistsException();
		return new Object(name.c_str(), flags);
	}
	else if (createMode == OPEN_ONLY)
	{
		if (object)
			return object;
		throw NotFoundException();
	}
	else
	{
		throw InvalidParameterException();
	}
}

Object* Kernel::Open(const char* pth, int flags)
{
	if (pth[0] == '/' && !pth[1])
		return obRoot;

	char* buf = new char[1024];
	char* path = new char[1024];
	Object *dir, *obj = 0;

	if (!ObGetFullPath(path, pth))
	{
		delete[] buf;
		delete[] path;
		SetError(STATUS_NOT_FOUND);
		return 0;
	}
	if (path[0] == '/' && !path[1])
		return obRoot;

	if ((dir = ParsePath(path, buf)))
	{
		if ((obj = Search(buf, dir)))
		{
			//if (obj->deleteInProgress)
			//	return 0;
			obj->refs++;
			if (flags & WAIT)
				obj->Wait();
			delete[] buf;
			delete[] path;
			return obj;
		}
	}
	if ((dir = ParsePath(path, buf, true)))
	{
		if (SUCCESS(dir->Query(buf, QUERY_OPEN, &obj)))
			obj->refs++;
		else
		{
			delete[] buf;
			delete[] path;
			SetError(STATUS_NOT_FOUND);
			return 0;
		}
		//if (obj->deleteInProgress)
		//	return 0;
		if (obj && (flags & WAIT))
			obj->Wait();
		if (flags & OVERWRITE)
			obj->query->Query(obj, QUERY_TRUNCATE, 0, 0, 0);
		delete[] buf;
		delete[] path;
		return obj;
	}
	SetError(STATUS_NOT_FOUND);
	delete[] buf;
	delete[] path;
	return 0;
}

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

int Kernel::SysOpenFile(const char* name, int mode, int flags, Object::Type* type)
{
	File* file = OpenFile(name, mode, flags);
	if (!file) {
		return GetError();
	}

	*type = file->GetObject()->GetType();
	return file->GetHandle();
}
