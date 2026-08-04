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

// Auxiliary vector tags. These are the System V ones and are not in the kernel's cut-down <elf.h>,
// which describes images rather than the stack a process starts on. The C library reads them from
// its own <elf.h>; the values are fixed by the ABI and agree.
constexpr uintptr_t kAuxNull = 0;
constexpr uintptr_t kAuxPageSize = 6;
constexpr uintptr_t kAuxEntry = 9;
constexpr uintptr_t kAuxSecure = 23;
constexpr uintptr_t kAuxRandom = 25;
constexpr uintptr_t kAuxExecFn = 31;

// What AT_RANDOM points at. The C library seeds its stack guard from these bytes, so the size is
// fixed by the ABI even though nothing here is random yet.
constexpr size_t kAuxRandomSize = 16;

Process::Process(unsigned id, const std::string &name, const void *image,
                 std::vector<std::string> &args)
    : Object("/System/Processes/" + std::to_string(id),
             InternalFlags::kDirectory | InternalFlags::kWaitableNotify),
      args_(args), entryPoint_(nullptr), handles_(std::make_unique<HandleTable>()), id_(id),
      imageName_(name), mappingLimit_(0), mappingNext_(0), pageDirectory_(0),
      priority_(Priority::kNormal), stackTop_(nullptr) {
  initializePageDirectory();

  if (id) {
    try {
      load(image);
    } catch (...) {
      // The address space is half built. Release it here rather than leaving the destructor to run
      // against a process that was never in the namespace.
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
  // The system process shares the kernel's address space and never owns one to release.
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

HandleTable &Process::handles() { return *handles_; }

void Process::initializePageDirectory() {
  if (!id_) {
    // The system process is the kernel: it runs in the address space boot built, and its threads
    // never leave the upper half.
    pageDirectory_ = currentPageDirectory();
    return;
  }

  pageDirectory_ = createUserAddressSpace();
}

bool Process::isSystem() { return !id_; }

// Places a statically linked executable into this process's address space.
//
// Static and ET_EXEC only: every segment goes at the address it was linked for, so there is nothing
// to relocate and no interpreter to run. A dynamic user image would need the whole of
// ElfExecutable's relocation machinery pointed at user memory, which is a separate problem from
// getting to ring three.
void Process::load(const void *image) {
  ElfExecutable elf(getName().c_str(), image);

  if (elf.ehdr()->e_type != ET_EXEC) {
    DbgPrintf("Process image is not a static executable (type %hu)", elf.ehdr()->e_type);
    throw InvalidFormatException();
  }

  // The end of the highest segment, which is where the anonymous mapping arena starts.
  uintptr_t imageEnd = 0;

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

    // The pages arrive zeroed, which is what a segment whose memory size exceeds its file size
    // wants for the remainder.
    allocateUserPages(pageDirectory_, address, phdr->p_memsz, permissions);
    copyToUserAddressSpace(pageDirectory_, address, addPtr(image, phdr->p_offset), phdr->p_filesz);

    imageEnd = std::max(imageEnd, phdr->p_vaddr + phdr->p_memsz);

    DbgPrintf("Process segment %hu: %p +%lx (%lx in file), flags %x", i, phdr->p_vaddr,
              phdr->p_memsz, phdr->p_filesz, phdr->p_flags);
  }

  if (!elf.ehdr()->e_entry || (elf.ehdr()->e_entry >= kUserAddressLimit)) {
    throw InvalidFormatException();
  }

  entryPoint_ = reinterpret_cast<void *>(elf.ehdr()->e_entry);

  // The anonymous mapping arena. It begins one page above the image, so that running off the end of
  // the last segment faults rather than landing in the heap, and stops one page below the stack for
  // the same reason from the other side.
  mappingNext_ = alignUp(imageEnd, kPageSize) + kPageSize;
  mappingLimit_ = kUserStackTop - kUserStackSize - kPageSize;

  if (mappingNext_ >= mappingLimit_) {
    DbgPrintf("Process image leaves no room for anonymous mappings");
    throw InvalidFormatException();
  }

  // One stack for the initial thread. A second user thread would need its own; nothing creates one
  // yet.
  allocateUserPages(pageDirectory_, reinterpret_cast<void *>(kUserStackTop - kUserStackSize),
                    kUserStackSize, MemoryPermissions::kReadWrite);

  stackTop_ = buildEntryStack();
  DbgPrintf("Process entry point %p, stack top %p, mappings %p-%p", entryPoint_, stackTop_,
            mappingNext_, mappingLimit_);
}

// Writes the System V initial process stack into the top of the stack allocated above, and returns
// the stack pointer the entry point begins with.
//
// The layout is fixed by the ABI, from the returned pointer upwards: the argument count, the
// argument pointers, a null, the environment pointers, a null, then tag and value pairs ending in
// AT_NULL. The strings the vectors point at sit above all of it. The C library walks exactly this
// on the way to main, so an error here shows up as a fault inside it rather than as anything that
// names the stack.
void *Process::buildEntryStack() {
  // Argument zero is the image name when the creator supplied nothing, which is what a program
  // printing its own name expects to find.
  std::vector<std::string> arguments = args_;
  if (arguments.empty()) {
    arguments.push_back(imageName_);
  }

  // Everything the vectors point at goes first, at the very top, so that the addresses are known
  // before the vectors that carry them are written.
  uintptr_t top = kUserStackTop;

  auto pushBytes = [&](const void *data, size_t size) {
    top -= size;
    copyToUserAddressSpace(pageDirectory_, reinterpret_cast<void *>(top), data, size);
    return top;
  };

  // Not random. The C library only requires that AT_RANDOM point at sixteen readable bytes, and
  // there is no entropy source here yet; this is the thing to revisit when there is one.
  const uint8_t seed[kAuxRandomSize] = {};
  auto randomAddress = pushBytes(seed, sizeof(seed));

  std::vector<uintptr_t> argumentAddresses;
  argumentAddresses.reserve(arguments.size());
  for (const auto &argument : arguments) {
    argumentAddresses.push_back(pushBytes(argument.c_str(), argument.size() + 1));
  }

  // The auxiliary vector. A statically linked image finds its own program headers through
  // __ehdr_start and does not need AT_PHDR, so the entries below are what a program reads for its
  // own sake rather than what the C library needs to start.
  const uintptr_t auxiliary[][2] = {
      {kAuxPageSize, kPageSize},
      {kAuxEntry, reinterpret_cast<uintptr_t>(entryPoint_)},
      {kAuxSecure, 0},
      {kAuxRandom, randomAddress},
      {kAuxExecFn, argumentAddresses.front()},
      {kAuxNull, 0},
  };

  // Everything from here down is machine words. Size the whole block first so that the alignment is
  // applied once, to the bottom: the ABI wants the entry point to see a sixteen byte aligned stack
  // pointer, and padding after the fact would move it.
  size_t words = 1                              // The argument count.
                 + argumentAddresses.size() + 1 // The argument vector and its terminator.
                 + 1                            // The empty environment's terminator.
                 + sizeof(auxiliary) / sizeof(uintptr_t);

  // An odd number of words would leave the stack pointer eight past a multiple of sixteen.
  top = alignDown(top - words * sizeof(uintptr_t), 16);

  std::vector<uintptr_t> block;
  block.reserve(words);
  block.push_back(argumentAddresses.size());
  for (auto address : argumentAddresses) {
    block.push_back(address);
  }

  block.push_back(0);

  // No environment yet. The terminating null still has to be there: the C library reads until it
  // finds one and then expects the auxiliary vector immediately after.
  block.push_back(0);

  for (const auto &entry : auxiliary) {
    block.push_back(entry[0]);
    block.push_back(entry[1]);
  }

  copyToUserAddressSpace(pageDirectory_, reinterpret_cast<void *>(top), block.data(),
                         block.size() * sizeof(uintptr_t));

  return reinterpret_cast<void *>(top);
}

void *Process::mapAnonymous(size_t size) {
  if (!size) {
    return nullptr;
  }

  auto rounded = alignUp(size, kPageSize);
  if ((rounded < size) || (rounded > mappingLimit_ - mappingNext_)) {
    return nullptr;
  }

  auto address = reinterpret_cast<void *>(mappingNext_);
  allocateUserPages(pageDirectory_, address, rounded, MemoryPermissions::kReadWrite);

  // A page of untouched address space between mappings, so that running off the end of one faults
  // instead of reaching the next.
  mappingNext_ += rounded + kPageSize;
  return address;
}

void Process::unmapAnonymous(void *address, size_t size) {
  freeUserPages(pageDirectory_, address, size);
}

void Process::setPriority(Priority priority) {
  priority_ = priority;

  /// \todo Reschedule threads.
  throw NotImplementedException();
}
} // namespace desktop::kernel
