/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Object manager
* Desktop Core Component
****************************************/

#include <exceptions.h>
#include <io.h>
#include <list>
#include <kernel.h>
#include <memory.h>
#include <object.h>
#include <process.h>
#include <runtime.h>
using namespace Kernel;
using namespace std;


/**
 * Returns full path, given a relative path.
 *
 * Parameters
 * --------------------
 *  - name:	Relative or absolute path name.
 *  - path: Absolute path returned by the function.
 */

bool Kernel::ObGetFullPath(char* fullPath, const char* relativePath)
{
    if (relativePath[0] != '/')
    {
        //CopyString(fullPath, GetCurrentProcess()->currentDir, 1024);
        if (fullPath[0] != '/' || fullPath[1] != 0)
            ConcatenateString(fullPath, "/", 1024);
        ConcatenateString(fullPath, relativePath, 1024);
    }
    else
        CopyString(fullPath, relativePath, 1024);

    int last = -1;
    for (int i=0; fullPath[i]; i++)
    {
        if (fullPath[i] == '/')
        {
            if (StringLength(fullPath) >= i + 3 && fullPath[i+1] == '.' && fullPath[i+2] == '.' && (fullPath[i+3] == '/' || !fullPath[i+3]))
            {
                if (last < 0)
                    return false;
                CopyString(fullPath + last, fullPath + i + 3, 1024);
                i = last - 1;
                last = -1;
                for (int x = i - 1; x >= 0; x--)
                {
                    if (fullPath[x] == '/')
                    {
                        last = x;
                        break;
                    }
                }
            }
            else if (fullPath[i+1] == '.' && (fullPath[i+2] == '/' || !fullPath[i+2]))
            {
                CopyString(fullPath + i, fullPath + i + 2, 1024);
                i--;
            }
            else
                last = i;
        }
    }

    if (!fullPath[0])
    {
        fullPath[0] = '/';
        fullPath[1] = 0;
    }
    return true;
}

/**
 * Resets an object child tree iterator to the beginning.
 *
 * Parameters
 * --------------------
 *  - handle: Handle of the parent object
 */

void Kernel::Reset(int handle)
{
    /*if (!GetCurrentProcess()->handles.count(handle)) {
        return;
    }
    File* file = GetCurrentProcess()->handles[handle];

    if (file->GetDirectoryIterator() == 0)
        file->SetDirectoryIterator(new ObjectIterator(file->GetObject()));
    else
        file->GetDirectoryIterator()->Reset();*/
}

Object* Kernel::ParsePath(char* name, char* buffer, bool query)
{
    Object *current, *obj;
    /*char ch;
    char* temp = new char[256];
    int i, t = 0;

    if (name[0] == '/')
    {
        current = obRoot;
        i = 1;
    }
    else
    {
        if (GetCurrentProcess())
            current = Open(GetCurrentProcess()->currentDir);
        else
            current = obRoot;
        i = 0;
    }

    while ((ch = name[i++]))
    {
        if (ch == '/')
        {
            temp[t] = 0;
            if ((obj = Search(temp, current)))
            {
                current = obj;
                temp[0] = 0;
                t = 0;
            }
            else
            {
                if (query)
                {
                    CopyString(buffer, temp, 1024);
                    ConcatenateString(buffer, (name+i-1), 1024);
                    delete[] temp;
                    return current;
                }
                delete[] temp;
                return 0;
            }
        }
        else
        {
            temp[t++] = ch;
        }
    }
    temp[t] = 0;

    CopyString(buffer, temp, 1024);
    delete[] temp;*/
    return current;
}

Object* Kernel::Search(const char* name, Object* dir)
{
    Object* obj;
    /*if (!dir)
    {
        if (GetCurrentProcess())
            dir = Open(GetCurrentProcess()->currentDir, false);
        else
            dir = obRoot;
    }
    TreeIterator* d = new TreeIterator(dir);
    while ((obj = (Object*)d->GetNextChild()))
    {
        if (CompareString(obj->name, name))
        {
            delete d;
            return obj;
        }
    }
    delete d;*/
    return 0;
}

Object* Kernel::ObChangeDirectory(const char* path)
{
    char* newPath;
    if ((StringLength(path) > 1) && (path[StringLength(path)-1] == '/'))
    {
        newPath = new char[StringLength(path) + 1];
        CopyString(newPath, path, StringLength(path));
    }
    else
        newPath = const_cast<char*>(path);

    /*Object* obj = Open(newPath);
    if (obj)
    {
        if (!obj->canHaveChildren)
        {
            if (newPath != path)
                delete[] newPath;
            throw NotADirectoryException();
        }
        ObGetFullPath(GetCurrentProcess()->currentDir, newPath);
        if (newPath != path)
            delete[] newPath;
        return obj;
    }
    else
    {
        if (newPath != path)
            delete[] newPath;
        throw NotFoundException();
    }*/
}

unsigned Kernel::GetAttributeSize(unsigned handle, char* name)
{
    /*Object* o;
    if ((o = GetObjectFromHandle(handle)))
        return o->GetAttributeSize(name);*/
    return 0;
}

int Kernel::GetSize(unsigned handle)
{
    Object* o;
    if ((o = GetObjectFromHandle(handle)))
        return o->GetSize();
    return -2;
}

Object* Kernel::GetObjectFromHandle(int handle)
{
    /*if (!GetCurrentProcess()->handles.count(handle)) {
        return 0;
    }

    return GetCurrentProcess()->handles[handle]->GetObject();*/
}

void Kernel::GetCurrentDirectory(char* path)
{
    //GetCurrentProcess()->GetWorkingDirectory(path);
}

unsigned Kernel::ObGetNameByHandle(unsigned handle, char* buffer)
{
    /*Object* o = GetObjectFromHandle(handle);
    if (!o)
        return 0;
    return o->GetName(buffer);*/
}

unsigned Kernel::ObGetIDByHandle(unsigned handle)
{
    /*Object* o = GetObjectFromHandle(handle);
    if (!o)
        return 0;
    return o->GetID();*/
}

void Kernel::ResetAttributes(unsigned handle)
{
    /*if (!GetCurrentProcess()->handles.count(handle)) {
        return;
    }
    File* file = GetCurrentProcess()->handles[handle];

    file->attributeIterator = file->GetObject()->attributes.begin();*/
}

int Kernel::ObWaitForMultipleObjectsByHandle(int num, unsigned objs[], bool waitAll, int timeout)
{
    /*Object* objects[num];
    for (int i=0; i<num; i++)
        objects[i] = GetObjectFromHandle(objs[i]);
    return ObWaitForMultipleObjects(num, objects, waitAll, timeout);*/
}
