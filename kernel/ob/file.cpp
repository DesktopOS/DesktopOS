#include <ob.h>
using namespace Kernel;

File::File(Object* object, int mode, int flags)
{
	this->object = object;
	this->mode = mode;
	position = 0;
}

File::~File()
{
	object->Close();
}

Status File::Close()
{
	return object->Close();
}

Status File::Delete()
{
	return object->Delete();
}

int File::GetID()
{
	return object->GetID();
}

char* File::GetName(char* name)
{
	object->GetName(name);
	return name;
}

fileoffset File::Read(char* buffer, fileoffset length)
{
	if (!(mode & FILE_READ)) {
		return STATUS_ACCESS_DENIED;
	}
	
	fileoffset lengthRead = object->Read(buffer, length, position);
	if (FAILURE(lengthRead)) {
		return lengthRead;
	} else {
		position += lengthRead;
		return lengthRead;
	}
}

Status File::Rename(const char* name)
{
	return object->SetName(name);
}

fileoffset File::Seek(fileoffset position, int mode)
{
	if (mode == SEEK_CURRENT) {
		this->position += position;
	} else if (mode == SEEK_BEGINNING) {
		this->position = position;
	} else if (mode == SEEK_END) {
		this->position = object->GetSize() + position;
	} else {
		return STATUS_INVALID_PARAMETER;
	}
	
	if (this->position < 0) {
		this->position = 0;
	}
	return this->position;
}

Status File::Wait()
{
	return object->Wait();
}

fileoffset File::Write(const char* buffer, fileoffset length)
{
	if (!(mode & FILE_WRITE)) {
		return STATUS_ACCESS_DENIED;
	}
	
	fileoffset lengthWritten = object->Write(buffer, length, position);
	if (FAILURE(lengthWritten)) {
		return lengthWritten;
	} else {
		position += lengthWritten;
		return lengthWritten;
	}
}
