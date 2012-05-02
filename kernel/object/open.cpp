/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Object opening and creation
*   Desktop Kernel Core Component
**********************************************************/
#include <exceptions.h>
#include <object.h>
#include <process.h>
using namespace Kernel;


///
/// \brief Create or open an existing object.
///
/// Responsible for enforcing CreateObjectMode options, instantiating objects,
/// and placing them into the object namespace.
///
/// \param path         : Full path to object to open or create.
/// \param flags        : Flags to pass to the object constructor.
/// \param createMode   : Whether the object should be created and/or opened.
///
/// \return RAII wrapper around the object.
///
ObjectRAII Kernel::CreateObject(
    const std::string& path,
    int flags,
    CreateObjectMode::Enum createMode)
{
    if (path.empty())
	{
		if ((createMode != CreateObjectMode::CreateOnly) &&
            (createMode != CreateObjectMode::OpenOrCreate))
		{
			throw InvalidParameterException();
		}

        return MAKE_OBJECT_RAII(new Object(flags));
	}

    {
        Lock lock(ObjectManager::GlobalLock);
        bool alreadyExists, isDirectory;
        auto token = ObjectManager::ValidatePath(path, &alreadyExists, &isDirectory);

        if (alreadyExists)
        {
            if (createMode == CreateObjectMode::CreateOnly)
            {
                throw AlreadyExistsException();
            }
            else
            {
                return ObjectManager::OpenFromValidationToken(token);
            }
        }
        else
        {
            if (createMode == CreateObjectMode::OpenOnly)
            {
                throw NotFoundException();
            }
            else if (!isDirectory)
            {
                throw NotADirectoryException();
            }
            else
            {
                Object* newObject = new Object(flags);
                ObjectManager::Add(path, newObject, token);
                return MAKE_OBJECT_RAII(newObject);
            }
        }
    }
}

ObjectRAII Kernel::Open(const std::string& path)
{
	Lock lock(ObjectManager::GlobalLock);
    bool alreadyExists, isDirectory;
    auto token = ObjectManager::ValidatePath(path, &alreadyExists, &isDirectory);

    if (!alreadyExists)
    {
        throw NotFoundException();
    }
    
    return ObjectManager::OpenFromValidationToken(token);
}

File* Kernel::OpenFile(const char* name, int mode, int flags)
{
	/*Object* object = Open(name);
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
	return newFile;*/
}

int Kernel::SysOpenFile(const char* name, int mode, int flags, ObjectType::Enum* type)
{
	/*File* file = OpenFile(name, mode, flags);
	if (!file) {
		return GetError();
	}

	*type = file->GetObject()->GetType();
	return file->GetHandle();*/
}