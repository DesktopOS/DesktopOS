/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Runtime object loading
 *   Desktop Test Suite
 **********************************************************/
// dladdr and Dl_info are POSIX 2024's, and mlibc declares them only for a translation unit that
// asks for that revision. Asked here rather than for the whole program, because it is the one place
// that wants them and turning a revision on for a program turns it on for every header the program
// includes. _DEFAULT_SOURCE goes with it: naming a revision otherwise turns the default set off.
#define _DEFAULT_SOURCE 1
#define _POSIX_C_SOURCE 202405L

#include <base/log.h>
#include <condition_variable>
#include <dlfcn.h>
#include <link.h>
#include <mutex>
#include <stddef.h>
#include <stdexcept>
#include <stdint.h>
#include <string.h>
#include <thread>

// What dlopen and its friends do once the process is running. See library/loader.md.
//
// A translation unit of its own for the feature-test macros above, and because what it checks is
// one story: an object nothing linked against is opened, asked for its names, called into, thrown
// out of, and found again by address.
namespace desktop {
int testRuntimeObjects();

namespace {

// The object the suite opens. Nothing links against it -- see apps/testsuite/plugin.cpp -- so this
// name is the only thing that reaches it.
alignas(8192) thread_local int StartupTls = 17;

bool startupTlsAligned() {
  auto address = reinterpret_cast<uintptr_t>(&StartupTls);
  // Hide the declared alignment from constant folding: this tests the loader's actual address.
  asm volatile("" : "+r"(address));
  return address % 8192 == 0;
}

bool pluginTlsAligned(void *handle) {
  auto address = dlsym(handle, "pluginTlsZero");
  return address && reinterpret_cast<uintptr_t>(address) % 8192 == 0;
}

constexpr const char *kPlugin = "libtestplugin.so";

// And the same file named as a path, which is a different name and so a different object. There is
// nothing else on the volume that nothing links against, and what is being checked is the naming
// rather than the file.
constexpr const char *kPluginPath = "/Desktop/Libraries/libtestplugin.so";

// Needs libtestplugin.so. See apps/testsuite/dependent.cpp.
constexpr const char *kDependent = "libtestdependent.so";
// Also needs it, and is opened globally. See apps/testsuite/global_dependent.cpp.
constexpr const char *kGlobalDependent = "libtestglobaldependent.so";
constexpr const char *kVulkanLoader = "libvulkan.so";

int report(const char *what) {
  base::logError("Runtime loading: %s.", what);
  return 1;
}

// dlerror answers once and then answers nothing, so a check that something failed is a check that
// it said why. Reading it here is also what leaves it clear for the next check.
int said(const char *what) {
  if (dlerror()) {
    return 0;
  }

  return report(what);
}

// What dl_iterate_phdr is asked to look for.
struct Search {
  uintptr_t wanted;
  bool found;
  size_t tlsIndex = 0;
  void *tlsData = nullptr;
};

int findObject(struct dl_phdr_info *info, size_t, void *state) {
  auto &search = *static_cast<Search *>(state);
  if (info->dlpi_addr == search.wanted) {
    search.found = true;
    search.tlsIndex = info->dlpi_tls_modid;
    search.tlsData = info->dlpi_tls_data;
  }

  return 0;
}
} // namespace
} // namespace desktop

int desktop::testRuntimeObjects() {
  int failures = 0;

  // Nothing has failed yet, so there is nothing to say.
  if (dlerror()) {
    failures += report("dlerror answered before anything had failed");
  }

  // The plugin's names are not reachable until it is opened, which is the whole claim being made
  // about what an object is before anything asks for it.
  if (dlsym(RTLD_DEFAULT, "pluginAnswer")) {
    failures += report("pluginAnswer resolved before the object was opened");
  }
  failures += said("dlsym did not say why it found nothing");

  if (dlopen("libnothingprovidesthis.so", RTLD_NOW)) {
    failures += report("a library that does not exist was opened");
  }
  failures += said("dlopen did not say why a missing library failed");

  // RTLD_NOLOAD asks whether it is there rather than putting it there.
  if (dlopen(kPlugin, RTLD_NOW | RTLD_NOLOAD)) {
    failures += report("RTLD_NOLOAD answered for an object that was not loaded");
  }
  failures += said("RTLD_NOLOAD did not say why it found nothing");

  // This thread has a TCB before the first TLS module is opened. Release and join it even if
  // opening fails, so a failed assertion cannot leave a waiting thread behind.
  struct Worker {
    std::mutex mutex;
    std::condition_variable ready;
    bool run = false;
    int (*check)(int, int) = nullptr;
    void *handle = nullptr;
    int failures = 0;
    ~Worker() { release(); }
    void release() {
      {
        std::lock_guard held(mutex);
        run = true;
      }
      ready.notify_one();
      if (thread.joinable()) {
        thread.join();
      }
    }
    std::thread thread{[this] {
      std::unique_lock held(mutex);
      ready.wait(held, [this] { return run; });
      if (check) {
        failures += !pluginTlsAligned(handle);
        failures += check(23, 53);
        auto value = static_cast<int *>(dlsym(handle, "pluginTlsValue"));
        failures += !value || *value != 53;
        failures += check(53, 54);
      }
    }};
  } worker;

  if (dlopen("libtesttlsrejected.so", RTLD_NOW)) {
    failures += report("a late fixed-offset TLS object was accepted");
  }
  failures += said("a fixed-offset TLS rejection did not explain the failure");

  auto *handle = dlopen(kPlugin, RTLD_NOW);
  if (!handle) {
    base::logError("Runtime loading: %s could not be opened: %s.", kPlugin, dlerror());
    return failures + 1;
  }

  if (dlerror()) {
    failures += report("dlerror answered after a successful open");
  }

  auto check = reinterpret_cast<int (*)(int, int)>(dlsym(handle, "pluginTlsCheck"));
  auto destroyed = reinterpret_cast<int (*)()>(dlsym(handle, "pluginTlsDestroyed"));
  auto value = static_cast<int *>(dlsym(handle, "pluginTlsValue"));
  if (!check || !destroyed || !value) {
    failures += report("TLS fixture symbols did not resolve");
  } else {
    failures += StartupTls != 17 || !startupTlsAligned();
    StartupTls = 18;
    failures += !pluginTlsAligned(handle);
    failures += check(24, 43);
    failures += *value != 43;
    worker.handle = handle;
    worker.check = check;
    worker.release();
    failures += worker.failures;
    // A later-created thread also starts from the template, rather than the opener's copy.
    std::thread later([&] {
      failures += StartupTls != 17 || !startupTlsAligned();
      failures += !pluginTlsAligned(handle);
      failures += check(23, 63);
      failures += check(63, 64);
    });
    later.join();
    failures += StartupTls != 18;
    failures += check(43, 44);
    if (destroyed() != 2) {
      failures += report("C++ TLS destructors did not run on both worker exits");
    }
  }

  auto *answer = reinterpret_cast<int (*)()>(dlsym(handle, "pluginAnswer"));
  if (!answer) {
    base::logError("Runtime loading: pluginAnswer was not found: %s.", dlerror());
    return failures + 1;
  }

  if (answer() != 42) {
    failures += report("pluginAnswer did not answer what it is written to answer");
  }

  // Data as well as a function: the two are in different segments and only one of them is what a
  // caller usually wants a handle for.
  if (auto *value = static_cast<int *>(dlsym(handle, "pluginValue")); !value || (*value != 7)) {
    failures += report("pluginValue was not found, or did not hold what it is written to hold");
  }

  // The Loader cannot call into the process it placed the object in, so the initialisers arrive in
  // its reply and the process runs them. This is what says that happened, and that it happened
  // before anything else in the object was called.
  auto *constructed = reinterpret_cast<const char *(*)()>(dlsym(handle, "pluginConstructed"));
  if (!constructed || !constructed() || strcmp(constructed(), "constructed")) {
    failures += report("the opened object's constructor did not run before it was called");
  }

  // A call out of the object and back into the C library the process was already built on, which is
  // the direction the relocations the Loader applied point.
  auto *measure = reinterpret_cast<size_t (*)(const char *)>(dlsym(handle, "pluginMeasure"));
  if (!measure || (measure("hello") != 5)) {
    failures += report("a call from the opened object into the C library did not work");
  }

  // Thrown there and caught here. The unwinder finds the object's frame descriptions through
  // dl_iterate_phdr, so this fails if an opened object is missing from the walk -- and it fails
  // nowhere earlier.
  auto *thrower = reinterpret_cast<void (*)()>(dlsym(handle, "pluginThrow"));
  if (!thrower) {
    failures += report("pluginThrow was not found");
  } else {
    auto caught = false;
    try {
      thrower();
    } catch (const std::runtime_error &thrown) {
      caught = !strcmp(thrown.what(), "thrown from an opened object");
    } catch (...) {
      failures += report("an exception from the opened object arrived as the wrong type");
    }

    if (!caught) {
      failures += report("an exception thrown in the opened object was not caught here");
    }
  }

  // Which object an address is in, and which name it falls within.
  Dl_info located{};
  if (!dladdr(reinterpret_cast<void *>(answer), &located)) {
    failures += report("dladdr did not recognise an address in the opened object");
  } else {
    if (!located.dli_sname || strcmp(located.dli_sname, "pluginAnswer")) {
      failures += report("dladdr put the wrong name to pluginAnswer");
    }

    if (located.dli_saddr != reinterpret_cast<void *>(answer)) {
      failures += report("dladdr put pluginAnswer at an address it is not at");
    }

    if (!located.dli_fname || !strstr(located.dli_fname, kPlugin)) {
      failures += report("dladdr put pluginAnswer in the wrong object");
    }
  }

  // And that the object is in the walk at all, at the base dladdr just reported.
  Search search{reinterpret_cast<uintptr_t>(located.dli_fbase), false};
  dl_iterate_phdr(findObject, &search);
  if (!search.found || !search.tlsIndex || !search.tlsData) {
    failures += report("dl_iterate_phdr does not report the opened object's TLS");
  }
  // Iteration must report an unallocated block as null, without creating one.
  std::thread iterationThread([&] {
    Search own{search.wanted, false};
    dl_iterate_phdr(findObject, &own);
    failures += !own.found || own.tlsIndex != search.tlsIndex || own.tlsData != nullptr;
    if (check) {
      failures += check(23, 73);
      dl_iterate_phdr(findObject, &own);
      failures += !own.tlsData || own.tlsData == search.tlsData;
    }
  });
  iterationThread.join();

  // Opened without RTLD_GLOBAL, so its names answer through its own handle and not to a lookup that
  // named no object.
  if (dlsym(RTLD_DEFAULT, "pluginAnswer")) {
    failures += report("an object opened RTLD_LOCAL answered a global lookup");
  }
  failures += said("dlsym did not say why a local object was not found globally");

  // A second local open whose object needs the first. The plugin is in the first open's group and
  // not global, and must still be what this object binds to.
  auto *dependent = dlopen(kDependent, RTLD_NOW);
  if (!dependent) {
    failures += report("an object needing a locally opened object could not be opened");
  } else {
    auto *dependentAnswer = reinterpret_cast<int (*)()>(dlsym(dependent, "dependentAnswer"));
    if (!dependentAnswer || (dependentAnswer() != 43)) {
      failures += report("an object did not reach a dependency another local open placed");
    }
  }

  // And now with it, which promotes what is already there rather than placing a second copy.
  if (dependent && value) {
    auto address = reinterpret_cast<int *(*)()>(dlsym(dependent, "dependentTlsAddress"));
    if (!address || address() != value) {
      failures += report("a later dependency resolved TLS to another block");
    }
    auto registers = reinterpret_cast<bool (*)()>(dlsym(dependent, "dependentTlsRegisters"));
    if (!registers || !registers()) {
      failures += report("the TLS descriptor resolver did not preserve vector registers");
    }
    auto next = reinterpret_cast<int (*)()>(dlsym(dependent, "dependentTlsNext"));
    if (!next || next() != 71 || next() != 72) {
      failures += report("TLS in a later opened object was not initialized");
    } else {
      std::thread descriptorThread([&] {
        failures += !registers || !registers();
        failures += next() != 71 || next() != 72;
        auto threadValue = static_cast<int *>(dlsym(dependent, "dependentTlsValue"));
        failures += !threadValue || *threadValue != 73;
      });
      descriptorThread.join();
    }
  }

  // A global open whose object needs the plugin while the plugin is still only local, as libva
  // opens its driver after a local open placed the libraries the driver needs: the plugin is in the
  // scope because this object needs it, though nothing global holds it.
  auto *globalDependent = dlopen(kGlobalDependent, RTLD_NOW | RTLD_GLOBAL);
  if (!globalDependent) {
    failures += report("an object opened globally could not reach a dependency only a local open "
                       "placed");
  } else {
    auto *globalAnswer =
        reinterpret_cast<int (*)()>(dlsym(globalDependent, "globalDependentAnswer"));
    if (!globalAnswer || (globalAnswer() != 44)) {
      failures += report("an object opened globally did not bind to its locally placed dependency");
    }
  }

  auto *shared = dlopen(kPlugin, RTLD_NOW | RTLD_GLOBAL);
  if (shared != handle) {
    failures += report("opening the same object twice answered with two different handles");
  }

  if (dlsym(RTLD_DEFAULT, "pluginAnswer") != reinterpret_cast<void *>(answer)) {
    failures += report("an object opened RTLD_GLOBAL did not answer a global lookup");
  }

  // Now that it is loaded, asking whether it is answers.
  auto *asked = dlopen(kPlugin, RTLD_NOW | RTLD_NOLOAD);
  if (asked != handle) {
    failures += report("RTLD_NOLOAD did not answer for an object that is loaded");
  }

  // A name with a slash in it is a path rather than a soname, answered by whatever file is at it
  // instead of by what the install's library directory holds. Which is how anything that finds its
  // own objects -- CPython's importer, for one -- names what it wants opened.
  //
  // A name is an identity here and nothing compares files, so this is a second object made of the
  // same bytes rather than another handle on the first. See library/loader.md.
  auto *atPath = dlopen(kPluginPath, RTLD_NOW);
  if (!atPath) {
    base::logError("Runtime loading: %s could not be opened by path: %s.", kPluginPath, dlerror());
    return failures + 1;
  }

  if (atPath == handle) {
    failures += report("an object opened by path answered with the handle of one opened by soname");
  }

  // The same path again names the same object, as a soname does.
  auto *atPathAgain = dlopen(kPluginPath, RTLD_NOW);
  if (atPathAgain != atPath) {
    failures += report("opening the same path twice answered with two different handles");
  }

  // The first object is global now, so the copy's constructor binds to its TLS symbols.
  // A lookup through the copy's handle still returns its own unchanged initialization image.
  auto copyValue = static_cast<int *>(dlsym(atPath, "pluginTlsValue"));
  if (!pluginTlsAligned(atPath) || !copyValue || *copyValue != 23 || copyValue == value ||
      (value && (dlsym(handle, "pluginTlsValue") != value || *value != 44))) {
    failures += report("TLS vector growth moved or shared an existing block");
  }

  auto *copy = reinterpret_cast<int (*)()>(dlsym(atPath, "pluginAnswer"));
  if (!copy || (copy() != 42)) {
    failures += report("the object opened by path did not answer through its own handle");
  } else if (copy == answer) {
    failures +=
        report("an object opened by path was not placed separately from the one opened by soname");
  }

  // Its dependencies are sonames however it was named, and were already loaded, so nothing of
  // libc++ or libbase was placed a second time to reach the C library from there.
  auto *copyMeasure = reinterpret_cast<size_t (*)(const char *)>(dlsym(atPath, "pluginMeasure"));
  if (!copyMeasure || (copyMeasure("hello") != 5)) {
    failures += report("a call from the object opened by path into the C library did not work");
  }

  if (dlopen("/Desktop/Libraries/libnothingprovidesthis.so", RTLD_NOW)) {
    failures += report("a path with no file at it was opened");
  }
  failures += said("dlopen did not say why a missing path failed");

  // The handle standing for the process itself, which is what a lookup with no object in mind
  // searches. malloc rather than anything of this program's: a program's own names are not in its
  // dynamic symbol table unless something outside it needed one.
  auto *self = dlopen(nullptr, RTLD_NOW);
  if (!self) {
    failures += report("dlopen(nullptr) did not answer with a handle on the process");
  } else if (dlsym(self, "malloc") != dlsym(RTLD_DEFAULT, "malloc")) {
    failures += report("the process handle and a global lookup disagree about malloc");
  }

  // Vulkan is optional to drawing clients, so its only static contract is a library that can be
  // opened and queried before an ICD is present. Device discovery is covered by the GPU run.
  auto *vulkan = dlopen(kVulkanLoader, RTLD_NOW);
  if (!vulkan) {
    base::logError("Runtime loading: %s could not be opened: %s.", kVulkanLoader, dlerror());
    failures++;
  } else {
    auto *version =
        reinterpret_cast<int32_t (*)(uint32_t *)>(dlsym(vulkan, "vkEnumerateInstanceVersion"));
    uint32_t supported = 0;
    if (!version || version(&supported) || supported < (uint32_t{1} << 22)) {
      failures += report("the Vulkan loader did not report Vulkan 1.0 or newer");
    }
  }

  if (dlclose(handle) || dlclose(shared) || dlclose(asked) || dlclose(atPath) || dlclose(self) ||
      (atPathAgain && dlclose(atPathAgain)) || (dependent && dlclose(dependent)) ||
      (globalDependent && dlclose(globalDependent)) || (vulkan && dlclose(vulkan))) {
    failures += report("closing an open handle failed");
  }

  // Closing gives back a reference and unloads nothing, so what was resolved through the handle
  // still works afterwards. It is a promise this system makes rather than one POSIX makes, and it
  // is what stops a close from turning every pointer taken out of the object into a fault.
  if (answer() != 42) {
    failures += report("the opened object stopped working once its handle was closed");
  }

  if (dlclose(handle) != -1) {
    failures += report("a handle with no references left was closed again and accepted");
  }
  failures += said("closing a handle too often did not say why it failed");

  return failures;
}
