/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process object
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/process.h>

namespace desktop::kernel {

std::atomic<unsigned> NextId(0);
static Process *SystemProcess;

Process::Process(unsigned id, const std::string &name, const void *image,
                 std::vector<std::string> &args)
    : Object("/System/Processes/" + std::to_string(id),
             InternalFlags::kDirectory | InternalFlags::kWaitableNotify),
      args_(args), entryPoint_(nullptr), id_(id), imageName_(name), pageDirectory_(0),
      priority_(Priority::kNormal), stackTop_(nullptr) {
  initializePageDirectory();

  if (id) {
    try {
      load(image);
    } catch (...) {
      //
      // The address space is half built. Release it here rather than leaving the destructor to run
      // against a process that was never in the namespace.
      //
      destroyUserAddressSpace(pageDirectory_);
      pageDirectory_ = 0;
      throw;
    }
  } else {
    currentPcb()->currentProcess = this;
    SystemProcess = this;
    reference();
  }

  initializationComplete();
}

Process::~Process() {
  //
  // The system process shares the kernel's address space and never owns one to release.
  //
  if (id_ && pageDirectory_) {
    destroyUserAddressSpace(pageDirectory_);
  }
}

ProcessRef Process::createSystemProcess() {
  if (SystemProcess) {
    throw InvalidOperationException();
  }

  std::vector<std::string> args;
  return (new Process(NextId++, "Kernel", nullptr, args))->makeShared<Process>();
}

ProcessRef Process::create(const std::string &name, const void *image,
                           std::vector<std::string> args) {
  if (!image) {
    throw InvalidParameterException();
  }

  return (new Process(NextId++, name, image, args))->makeShared<Process>();
}

unsigned Process::getId() { return id_; }

const std::string &Process::getImageName() const { return imageName_; }

void *Process::getEntryPoint() const { return entryPoint_; }

physaddr_t Process::getPageDirectory() const { return pageDirectory_; }

Process::Priority Process::getPriority() { return priority_; }

void *Process::getStackTop() const { return stackTop_; }

void Process::initializePageDirectory() {
  if (!id_) {
    //
    // The system process is the kernel: it runs in the address space boot built, and its threads
    // never leave the upper half.
    //
    pageDirectory_ = currentPageDirectory();
    return;
  }

  pageDirectory_ = createUserAddressSpace();
}

bool Process::isSystem() { return !id_; }

//
// Places a statically linked executable into this process's address space.
//
// Static and ET_EXEC only: every segment goes at the address it was linked for, so there is nothing
// to relocate and no interpreter to run. A dynamic user image would need the whole of
// ElfExecutable's relocation machinery pointed at user memory, which is a separate problem from
// getting to ring three.
//
void Process::load(const void *image) {
  ElfExecutable elf(getName().c_str(), image);

  if (elf.ehdr()->e_type != ET_EXEC) {
    DbgPrintf("Process image is not a static executable (type %hu)", elf.ehdr()->e_type);
    throw InvalidFormatException();
  }

  for (ElfW(Half) i = 0; i < elf.ehdr()->e_phnum; ++i) {
    auto phdr = elf.phdr(i);
    if (phdr->p_type != PT_LOAD) {
      continue;
    }

    if ((phdr->p_vaddr >= kUserAddressLimit) ||
        (phdr->p_memsz > kUserAddressLimit - phdr->p_vaddr)) {
      DbgPrintf("Process segment %hu does not fit in user space", i);
      throw InvalidFormatException();
    }

    MemoryPermissions permissions;
    if ((phdr->p_flags & (PF_W | PF_X)) == PF_W) {
      permissions = MemoryPermissions::kReadWrite;
    } else if ((phdr->p_flags & (PF_W | PF_X)) == PF_X) {
      permissions = MemoryPermissions::kReadExecute;
    } else if ((phdr->p_flags & (PF_R | PF_W | PF_X)) == PF_R) {
      permissions = MemoryPermissions::kRead;
    } else {
      DbgPrintf("Process segment %hu has unsupported permissions %x", i, phdr->p_flags);
      throw InvalidFormatException();
    }

    auto address = reinterpret_cast<void *>(phdr->p_vaddr);

    //
    // The pages arrive zeroed, which is what a segment whose memory size exceeds its file size
    // wants for the remainder.
    //
    allocateUserPages(pageDirectory_, address, phdr->p_memsz, permissions);
    copyToUserAddressSpace(pageDirectory_, address, addPtr(image, phdr->p_offset), phdr->p_filesz);

    DbgPrintf("Process segment %hu: %p +%lx (%lx in file), flags %x", i, phdr->p_vaddr,
              phdr->p_memsz, phdr->p_filesz, phdr->p_flags);
  }

  if (!elf.ehdr()->e_entry || (elf.ehdr()->e_entry >= kUserAddressLimit)) {
    throw InvalidFormatException();
  }

  entryPoint_ = reinterpret_cast<void *>(elf.ehdr()->e_entry);

  //
  // One stack for the initial thread. A second user thread would need its own; nothing creates one
  // yet.
  //
  allocateUserPages(pageDirectory_, reinterpret_cast<void *>(kUserStackTop - kUserStackSize),
                    kUserStackSize, MemoryPermissions::kReadWrite);

  stackTop_ = reinterpret_cast<void *>(kUserStackTop);
  DbgPrintf("Process entry point %p, stack top %p", entryPoint_, stackTop_);
}

void Process::setPriority(Priority priority) {
  priority_ = priority;

  /// \todo Reschedule threads.
  throw NotImplementedException();
}
} // namespace desktop::kernel
