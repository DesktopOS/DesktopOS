/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Desktop Standard Library
 * Desktop Core Library
 ****************************************/

#ifndef DESKTOP_H_131F1E7
#define DESKTOP_H_131F1E7

#include <const.h>
#include <driver.h>
#include <new>
#include <stdlib.h>
#include <string>
#include <sys/mman.h>
typedef unsigned long size_t;
#define SYSCALL(a)                                                                                                     \
  __asm__ __volatile__("mov %1, %%eax; mov %2, %%edx; int $80; mov %%eax, %0"                                          \
                       : "=m"(retval)                                                                                  \
                       : "r"(a), "r"(param)                                                                            \
                       : "eax", "edx");

typedef unsigned long Handle, Size;
typedef long long fileoffset;

namespace Desktop {
class Exception {};

enum Access { ReadWrite = 2, ReadOnly = 0 };

enum BetaStatus { VERSION_ALPHA_1 = 1, VERSION_BETA_1 = 100, VERSION_RC_1 = 1000, VERSION_FINAL = 10000 };

enum ExecutableType { LIBRARY = 0, PROGRAM = 1 };

enum ProcessorType {
  ARCHITECTURE_INTEL_I386 = 386,
  PROCESSOR_AMD_UNKNOWN = 20000,
  PROCESSOR_AMD_UNKNOWN_686 = 26000,
  PROCESSOR_AMD_ATHLON = 26250,
  PROCESSOR_AMD_DURON = 26500,
  PROCESSOR_AMD_UNKNOWN_786 = 27000,
  PROCESSOR_AMD_ATHLON_64 = 27250,
  PROCESSOR_AMD_OPTERON = 27500,
  PROCESSOR_INTEL_UNKNOWN = 10000,
  PROCESSOR_INTEL_UNKNOWN_686 = 16000,
  PROCESSOR_INTEL_PENTIUM_PRO = 16250,
  PROCESSOR_INTEL_PENTIUM_II = 16500,
  PROCESSOR_INTEL_PENTIUM_III = 16750,
  PROCESSOR_INTEL_UNKNOWN_786 = 17000,
  PROCESSOR_INTEL_PENTIUM_4 = 17250,
  PROCESSOR_GENERIC_UNKNOWN = 30000,
  PROCESSOR_GENERIC_686 = 36000
};

typedef struct {
  char name[256];
  ObjectType type;
  int size;
  bool isDirectory;
} ObjectInfo;

struct SystemInfo {
  ProcessorType architecture;
  ProcessorType processor;
  unsigned totalMemory;
};

struct Time {
  unsigned char second, minute, hour, day, month;
  int year;
};

struct Version {
  unsigned major, minor, subminor;
  BetaStatus betaStatus;
};

class Object {
public:
  Object(unsigned);
  Object(const Object &rhs);
  ~Object();

  Status Close();
  Status Delete();
  AttributeType GetAttribute(char *name, void *buffer);
  unsigned GetAttributeSize(char *name);
  unsigned GetID();
  unsigned GetName(char *name);
  AttributeType GetNextAttribute(char *name, void *buffer, unsigned size = 0);
  bool GetNextChild(ObjectInfo *info);
  int GetSize();
  ObjectType GetType();
  fileoffset Read(char *buffer, fileoffset length, fileoffset start = -1);
  void Reset();
  void ResetAttributes();
  fileoffset Seek(fileoffset position, int mode);
  void SetAttribute(char *name, void *buffer, AttributeType type = STRING, unsigned size = 0);
  Status SetName(const char *name);
  Status Wait();
  fileoffset Write(const char *buffer, fileoffset length = -1, fileoffset start = -1);

  Handle handle;

protected:
  class Reference {
  public:
    void AddRef() { refcount++; }
    int Release() { return --refcount; }

  private:
    int refcount;
  };

  Reference *reference;
  ObjectType type;
};

class Event : public Object {
public:
  Event(unsigned handle = 0);
  Event(const Event &rhs);

  bool GetStatus();
  void Pulse();
  void SetStatus(bool status);
};

class Semaphore : public Object {
public:
  Semaphore(unsigned handle = 0);
  Semaphore(const Semaphore &rhs);

  Status Release();
};

class Timer : public Object {
public:
  Timer(unsigned handle = 0);
  Timer(const Timer &rhs);

  unsigned GetTimeRemaining();
};

class Process : public Object {
public:
  Process(unsigned handle = 0);
  Process(const Process &rhs);

  int GetArguments(char *args[]);
  unsigned GetMemoryUsage();
  Process *GetParentProcess();
  unsigned GetPriority();
  unsigned GetProcessingTime();
  void GetProcessName(char *name);
  void GetWorkingDirectory(char *path);
  void SetPriority(Priority priority);
  Status Terminate();
};

class Mapping : public Object {
public:
  Mapping(unsigned handle = 0);
  Mapping(const Mapping &rhs);

  void *Map(void *base = 0, Process *process = 0);
};

class Thread : public Object {
public:
  Thread(unsigned handle = 0);
  Thread(const Thread &rhs);

  unsigned GetAbsolutePriority();
  unsigned GetPriority();
  unsigned GetProcessingTime();
  void Resume();
  void SetPriority(ThreadPriority priority);
  void Suspend();
  void Terminate();
};

class Device : public Object {
public:
  Device(unsigned handle = 0);
  Device(const Device &rhs);

  Status Attach(Device *filter, AttachPosition position = ATTACH_TOP);
  int Control(int, unsigned param1 = 0, unsigned param2 = 0, unsigned param3 = 0, unsigned param4 = 0,
              unsigned param5 = 0);
};

class Driver : public Object {
public:
  Driver(unsigned handle = 0);
  Driver(const Driver &rhs);
};

extern Object *input;
extern Object *output;
extern Object *error;

void *AllocateVirtualMemory(unsigned size = 0x1000, Flags flags = 0, void *preferredBase = 0, void *physicalBacking = 0,
                            Process *process = 0);
Status ChangeDirectory(char *path);
bool ConcatenateString(char *dest, const char *src, unsigned size);
bool CopyString(char *dest, const char *src, unsigned size);
Driver CreateDriver(const std::string &name, int flags = 0);
Object CreateObject(const std::string &name, int flags = 0, CreateObjectMode createMode = CREATE_ONLY);
Process CreateProcess(const std::string &name, int flags = 0, char **args = 0, Priority priority = MEDIUM);
Semaphore CreateSemaphore(const std::string &name, int flags = 0, CreateObjectMode createMode = CREATE_ONLY,
                          int signaled = 0);
Thread CreateThread(void (*address)(), int flags = 0, Process ps = 0, ThreadPriority priority = THREAD_MEDIUM);
void Debug(const char *message, unsigned num = 0);
Status Delete(char *filename);
unsigned EndianFlip(const void *number);
unsigned EndianFlip24(const void *number);
unsigned short EndianFlip16(const void *number);
int FreeVirtualMemory(void *address, unsigned size = 0x1000, Process *process = 0);
void GetCurrentDirectory(char *path);
Process *GetCurrentProcess();
Thread *GetCurrentThread();
void GetCurrentTime(Time *time);
Status GetError();
void GetFullPath(char *fullPath, const char *relativePath);
void GetSystemInformation(SystemInfo *info);
unsigned GetUptime();
unsigned GetVersion(Version *version);
Status LoadLibrary(char *name);
Status Mount(Object *image, const char *directory, const char *filesystem);
Object *Open(const char *path, int mode = 0xFFFFFFFF, int flags = 0);
void PadString(const char *src, char *dest, unsigned padding);
void *ResolveSymbol(char *name);
Status SetError(Status error);
Status Shutdown();
void Sleep(unsigned time);
unsigned StringLength(char *str);
char *SubString(const char *str, char c);
void ThreadStartup(void (*main)());
int ToInteger(char *str);
void ToString(unsigned int val, char *buffer, int radix = 10, int padding = 0, bool prefix = true);
char *ToUppercase(char *dest, const char *src);
int WaitForMultipleObjects(int num, Object *objs[], bool waitAll = false, int timeout = -1);
void Yield();
} // namespace Desktop

#endif
