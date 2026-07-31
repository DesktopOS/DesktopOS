/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * System call
 * Desktop Core Library
 ****************************************/

#include <desktop.h>
using namespace Desktop;

extern unsigned long param[8];
extern unsigned long retval;

Object Desktop::CreateObject(const std::string &name, int flags, CreateObjectMode createMode) {
  unsigned handle;
  param[0] = reinterpret_cast<unsigned>(name.c_str());
  param[1] = flags;
  param[2] = createMode;
  param[3] = reinterpret_cast<unsigned>(&handle);
  SYSCALL(CREATE_OBJECT);
  return Object(handle);
}

Object::Object(unsigned h) : handle(h) {
  reference = new Reference();
  reference->AddRef();
}

Object::Object(const Object &rhs) : handle(rhs.handle), type(rhs.type) { reference->AddRef(); }

Object::~Object() {
  if (reference->Release() <= 0) {
    delete reference;
    if (handle)
      Close();
  }
}

Status Object::Close() {
  param[0] = handle;
  SYSCALL(OBJECT_CLOSE);
  return (Status)retval;
}

Status Object::Delete() {
  param[0] = handle;
  SYSCALL(OBJECT_DELETE);
  return (Status)retval;
}

AttributeType Object::GetAttribute(char *name, void *buffer) {
  param[0] = handle;
  param[1] = (unsigned)name;
  param[2] = (unsigned)buffer;
  SYSCALL(OBJECT_GET_ATTRIBUTE);
  return (AttributeType)retval;
}

unsigned Object::GetAttributeSize(char *name) {
  param[0] = handle;
  param[1] = (unsigned)name;
  SYSCALL(OBJECT_GET_ATTRIBUTE_SIZE);
  return retval;
}

unsigned Object::GetID() {
  param[0] = handle;
  SYSCALL(OBJECT_GET_ID);
  return retval;
}

unsigned Object::GetName(char *name) {
  param[0] = handle;
  param[1] = (unsigned)name;
  SYSCALL(OBJECT_GET_NAME);
  return retval;
}

AttributeType Object::GetNextAttribute(char *name, void *buffer, unsigned size) {
  param[0] = handle;
  param[1] = (unsigned)name;
  param[2] = (unsigned)buffer;
  param[3] = size;
  SYSCALL(OBJECT_GET_NEXT_ATTRIBUTE);
  return (AttributeType)retval;
}

int Object::GetSize() {
  param[0] = handle;
  SYSCALL(OBJECT_GET_SIZE);
  return retval;
}

void Object::ResetAttributes() {
  param[0] = handle;
  SYSCALL(OBJECT_RESET_ATTRIBUTES);
}

fileoffset Object::Seek(fileoffset position, int mode) {
  param[0] = handle;
  param[1] = position & 0xFFFFFFFF;
  param[2] = position >> 32;
  param[3] = mode;
  SYSCALL(FILE_SEEK);
  return retval;
}

void Object::SetAttribute(char *name, void *buffer, AttributeType type, unsigned size) {
  param[0] = handle;
  param[1] = (unsigned)name;
  param[2] = (unsigned)buffer;
  param[3] = type;
  param[4] = size;
  SYSCALL(OBJECT_SET_ATTRIBUTE);
}

Status Object::SetName(const char *name) {
  param[0] = handle;
  param[1] = (unsigned)name;
  SYSCALL(OBJECT_SET_NAME);
  return (Status)retval;
}

bool Object::GetNextChild(ObjectInfo *info) {
  param[0] = handle;
  param[1] = (unsigned)info;
  SYSCALL(OBJECT_GET_NEXT_CHILD);
  return retval;
}

ObjectType Object::GetType() { return type; }

fileoffset Object::Write(const char *buffer, fileoffset length, fileoffset start) {
  fileoffset ret = 0;
  param[0] = handle;
  param[1] = (unsigned)buffer;
  param[2] = length & 0xFFFFFFFF;
  param[3] = length >> 32;
  param[4] = start & 0xFFFFFFFF;
  param[5] = start >> 32;
  param[6] = reinterpret_cast<unsigned>(&ret);
  SYSCALL(OBJECT_WRITE);
  return ret;
}

fileoffset Object::Read(char *buffer, fileoffset length, fileoffset start) {
  fileoffset ret = 0;
  param[0] = handle;
  param[1] = (unsigned)buffer;
  param[2] = length & 0xFFFFFFFF;
  param[3] = length >> 32;
  param[4] = start & 0xFFFFFFFF;
  param[5] = start >> 32;
  param[6] = reinterpret_cast<unsigned>(&ret);
  SYSCALL(OBJECT_READ);
  return ret;
}

void Object::Reset() {
  param[0] = handle;
  SYSCALL(OBJECT_RESET);
}

Status Object::Wait() {
  param[0] = handle;
  SYSCALL(OBJECT_WAIT);
  return (Status)retval;
}
