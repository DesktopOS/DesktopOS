#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

extern char **environ;

static int probe(void) {
  void *library = dlopen("@rpath/vulkan.1.framework/vulkan.1", RTLD_NOW | RTLD_LOCAL);
  if (!library) {
    fprintf(stderr, "Vulkan loader: %s\n", dlerror());
    return 1;
  }
  PFN_vkGetInstanceProcAddr get = dlsym(library, "vkGetInstanceProcAddr");
  if (!get)
    return 1;
  PFN_vkCreateInstance create = (PFN_vkCreateInstance)get(VK_NULL_HANDLE, "vkCreateInstance");
  const char *extensions[] = {VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME};
  VkApplicationInfo application = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                                   .pApplicationName = "DesktopOS host probe",
                                   .apiVersion = VK_API_VERSION_1_1};
  VkInstanceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                               .flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR,
                               .pApplicationInfo = &application,
                               .enabledExtensionCount = 1,
                               .ppEnabledExtensionNames = extensions};
  VkInstance instance;
  VkResult result = create(&info, NULL, &instance);
  if (result != VK_SUCCESS) {
    fprintf(stderr, "Vulkan instance creation failed: %d\n", result);
    return 1;
  }
  PFN_vkEnumeratePhysicalDevices enumerate =
      (PFN_vkEnumeratePhysicalDevices)get(instance, "vkEnumeratePhysicalDevices");
  PFN_vkGetPhysicalDeviceProperties properties =
      (PFN_vkGetPhysicalDeviceProperties)get(instance, "vkGetPhysicalDeviceProperties");
  PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)get(instance, "vkDestroyInstance");
  uint32_t count = 0;
  int found = 0;
  if (enumerate(instance, &count, NULL) == VK_SUCCESS && count) {
    VkPhysicalDevice *devices = calloc(count, sizeof(*devices));
    if (devices && enumerate(instance, &count, devices) == VK_SUCCESS) {
      for (uint32_t index = 0; index < count; ++index) {
        VkPhysicalDeviceProperties device;
        properties(devices[index], &device);
        if (device.apiVersion >= VK_API_VERSION_1_1 &&
            (device.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ||
             device.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)) {
          printf("Host Vulkan: %s (%u.%u.%u)\n", device.deviceName,
                 VK_API_VERSION_MAJOR(device.apiVersion), VK_API_VERSION_MINOR(device.apiVersion),
                 VK_API_VERSION_PATCH(device.apiVersion));
          found = 1;
        }
      }
    }
    free(devices);
  }
  destroy(instance, NULL);
  dlclose(library);
  if (!found)
    fprintf(stderr, "No hardware Vulkan 1.1 device is available.\n");
  return found ? 0 : 1;
}

int main(int argc, char **argv) {
  if (argc == 2 && strcmp(argv[1], "--probe") == 0)
    return probe();
  if (argc < 3) {
    fprintf(stderr, "usage: desktop-qemu library qemu-arguments...\n");
    return 2;
  }
  void *library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!library) {
    fprintf(stderr, "QEMU library: %s\n", dlerror());
    return 1;
  }
  void (*initialize)(int, char **, char **) = dlsym(library, "qemu_init");
  int (*entry)(int, char **) = dlsym(library, "main");
  void (*loop)(void) = dlsym(library, "qemu_main_loop");
  void (*cleanup)(void) = dlsym(library, "qemu_cleanup");
  if (!initialize || (!entry && (!loop || !cleanup))) {
    fprintf(stderr, "The QEMU library does not export the required entry points.\n");
    return 1;
  }
  initialize(argc - 1, argv + 1, environ);
  if (entry)
    return entry(argc - 1, argv + 1);
  loop();
  cleanup();
  return 0;
}
