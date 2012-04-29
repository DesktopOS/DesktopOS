#include <object.h>
#include <process.h>
using namespace Kernel;

extern unsigned obNextId;

File::File(Object* object, int mode, int flags, int handle)
{
	/*this->object = object;
	this->mode = mode;
	position = 0;
	directoryIterator = 0;
	if (handle == -1) {
		this->handle = obNextId++;
	} else {
		this->handle = handle;
	}*/
}

File::~File()
{
	//Close();
}

bool File::operator==(const int& rhs)
{
	//return handle == rhs;
}

Status File::Close()
{
	//TODO: delete handle
	//return object->Close();
}

Status File::Delete()
{
	//return object->Delete();
}

ObjectIterator* File::GetDirectoryIterator()
{
	//return directoryIterator;
}

int File::GetHandle()
{
	//return handle;
}

int File::GetID()
{
	//return object->GetID();
}

char* File::GetName(char* name)
{
	/*object->GetName(name);
	return name;*/
}

Object* File::GetObject()
{
	//return object;
}

fileoffset File::Read(char* buffer, fileoffset length, fileoffset start)
{
	/*if (!(mode & FILE_READ)) {
		return STATUS_ACCESS_DENIED;
	}

	if (start == -1) {
		start = position;
	}

	fileoffset lengthRead = object->Read(buffer, length, start);
	if (FAILURE(lengthRead)) {
		return lengthRead;
	} else {
		position += lengthRead;
		return lengthRead;
	}*/
}

Status File::Rename(const char* name)
{
	//return object->SetName(name);
}

fileoffset File::Seek(fileoffset position, int mode)
{
	/*if (mode == SEEK_CURRENT) {
		this->position += position;
	} else if (mode == SEEK_BEGINNING) {
		this->position = position;
	} else if (mode == SEEK_ENDING) {
		this->position = object->GetSize() + position;
	} else {
		return STATUS_INVALID_PARAMETER;
	}

	if (this->position < 0) {
		this->position = 0;
	}
	return this->position;*/
}

ObjectIterator* File::SetDirectoryIterator(ObjectIterator* itr)
{
	/*directoryIterator = itr;
	return itr;*/
}

Status File::Wait()
{
	//return object->Wait();
}

fileoffset File::Write(const char* buffer, fileoffset length, fileoffset start)
{
	/*if (!(mode & FILE_WRITE)) {
		return STATUS_ACCESS_DENIED;
	}

	if (start == -1) {
		start = position;
	}

	fileoffset lengthWritten = object->Write(buffer, length, start);
	if (FAILURE(lengthWritten)) {
		return lengthWritten;
	} else {
		position += lengthWritten;
		return lengthWritten;
	}*/
}

int Kernel::ObCreateFileFromObject(Object* object)
{
	/*File* newFile = new File(object);
	GetCurrentProcess()->handles[newFile->GetHandle()] = newFile;
	return newFile->GetHandle();*/
}

fileoffset Kernel::SysSeek(int handle, fileoffset position, int mode)
{
	/*File* o;
	if ((o = GetFileFromHandle(handle)))
		return o->Seek(position, mode);
	else
		return STATUS_INVALID_HANDLE;*/
}