/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Driver manager
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/io.h>

namespace desktop::kernel {

ElfExecutable KernelExecutable("Kernel", &__executable_start);
ModuleList Modules;
Spinlock ModulesLock(Irql::kHigh);

Driver::Driver(const std::string &path, void *address)
    : Object("/System/Drivers/" + path.substr(path.find_last_of('/') + 1)), m_addDevice(nullptr),
      m_elf(new ElfExecutable(getName().c_str(), address, &KernelExecutable)),
      m_state(State::kUninitialized), m_unload(nullptr) {
  //
  // Determine the span of memory needed to load the driver.
  //
  uintptr_t lowest = -1;
  uintptr_t highest = 0;
  for (uint16_t i = 0; i < m_elf->ehdr()->e_phnum; ++i) {
    auto phdr = m_elf->phdr(i);
    if (phdr->p_type != PT_LOAD) {
      continue;
    }

    if (phdr->p_flags & (PF_R | PF_W | PF_X)) {
      //
      // Create a local copy of the PT_LOAD headers which reference accessible memory. This is
      // important during driver unload when the driver backing memory may not be available.
      //
      m_phdrs.push_back(*phdr);
    }

    lowest = std::min(lowest, phdr->p_vaddr);
    highest = std::max(highest, phdr->p_vaddr + phdr->p_memsz);
  }

  //
  // Reserve a memory range for the driver.
  //
  m_size = highest - lowest;
  auto base = reserveMapping(m_size);

  //
  // Keep the driver object alive as long as the driver is loaded.
  //
  reference();

  m_state = State::kReserved;
  DbgPrintf("Driver '%s' loaded at %p", getName().c_str(), base);

  try {
    //
    // Commit pages and copy driver content into them.
    //
    for (auto phdr = m_phdrs.cbegin(); phdr != m_phdrs.cend(); ++phdr) {
      commitPages(addPtr(base, phdr->p_vaddr), phdr->p_memsz, MemoryPermissions::kReadWrite);

      //
      // Copy the driver contents into the new pages.
      //
      memcpy(addPtr(base, phdr->p_vaddr), addPtr(address, phdr->p_offset), phdr->p_filesz);

      //
      // If there is remaining valid memory not backed by file (e.g. bss), zero the contents.
      //
      if (phdr->p_filesz < phdr->p_memsz) {
        memset(addPtr(base, phdr->p_vaddr + phdr->p_filesz), 0, phdr->p_memsz - phdr->p_filesz);
      }

      //
      // Pages may be read-write, read-execute, read-only, or no access. Any other combination
      // (i.e. RWX) is prohibited.
      //
      MemoryPermissions permissions;
      if ((phdr->p_flags & (PF_W | PF_X)) == PF_W) {
        //
        // Region is already protected as read-write.
        //
        continue;
      } else if ((phdr->p_flags & (PF_W | PF_X)) == PF_X) {
        permissions = MemoryPermissions::kReadExecute;
      } else if ((phdr->p_flags & (PF_R | PF_W | PF_X)) == PF_R) {
        permissions = MemoryPermissions::kRead;
      } else {
        throw InvalidFormatException();
      }

      protectPages(addPtr(base, phdr->p_vaddr), phdr->p_memsz, permissions);
    }

    //
    // Set the new base address of the image. The original mapping is not used beyond this point.
    //
    m_elf->base(base);

    //
    // Process the dynamic segment and relocations. After this, the image can be executed.
    //
    m_elf->processDynamic();
    m_elf->processRelocations();

    //
    // Resolve driver exports.
    //
    auto initializeDriver =
        reinterpret_cast<void (*)(DriverRef)>(m_elf->getSymbolAddress("initializeDriver"));

    try {
      m_addDevice = reinterpret_cast<void (*)(ObjectRef)>(m_elf->getSymbolAddress("addDevice"));
      m_unload = reinterpret_cast<void (*)()>(m_elf->getSymbolAddress("unloadDriver"));
    } catch (UnresolvedSymbolException) {
      //
      // These functions are not required.
      //
    }

    //
    // Add the driver to the loaded modules list.
    //
    {
      Lock::Region lock(ModulesLock);
      Modules.push_back(*m_elf.get());
    }

    //
    // Call the initialization routine specified in the dynamic segment.
    //
    m_elf->initializeModule();
    m_state = State::kInitCalled;

    //
    // Call the driver initialization function.
    //
    initializeDriver(makeShared<Driver>());
  } catch (...) {
    unload();
    throw;
  }

  m_state = State::kInitialized;
  initializationComplete();
}

void Driver::addDevice(ObjectRef device) {
  if (m_state < State::kInitialized) {
    throw NotReadyException();
  }

  if (!m_addDevice) {
    throw NotImplementedException();
  }

  m_addDevice(device);
}

DriverRef Driver::load(const std::string &path, void *address) {
  return (new Driver(path, address))->makeShared<Driver>();
}

void Driver::unload() {
  if (m_state >= State::kInitialized) {
    if (m_unload) {
      m_unload();
    }
  }

  if (m_state >= State::kInitCalled) {
    m_elf->uninitializeModule();
  }

  if (m_state >= State::kReserved) {
    if (m_elf->is_linked()) {
      Lock::Region lock(ModulesLock);
      Modules.erase(ModuleList::s_iterator_to(*m_elf.get()));
    }

    for (auto phdr = m_phdrs.cbegin(); phdr != m_phdrs.cend(); ++phdr) {
      decommitPages(addPtr(m_elf->base(), phdr->p_vaddr), phdr->p_memsz);
    }
  }
}
} // namespace desktop::kernel
