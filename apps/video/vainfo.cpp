/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   vainfo
 *   Desktop Video Utilities
 **********************************************************/
#include <base/process.h>
#include <stdio.h>
#include <vector>

#include <va/va.h>
#include <va/va_desktop.h>
#include <va/va_str.h>

// Reports the VA-API driver and the profiles and entry points it offers, and checks that it can set
// up decoding.
//
// For every profile the driver decodes, it creates a decode context with its surfaces and destroys
// it again, which allocates GPU memory and, in radeonsi, a decoder for the video engine. Nothing is
// decoded: that would need a parser for each codec's stream.
//
// Exits 0 when everything succeeded, 2 when there is no driver, as on a machine without a GPU one
// serves, and 1 on any other failure.
namespace {
constexpr int kNoDriver = 2;
constexpr int kWidth = 1280;
constexpr int kHeight = 720;
constexpr int kSurfaces = 4;

int fail(const char *what, VAProfile profile, VAStatus status) {
  fprintf(stderr, "vainfo: %s for %s failed: %s\n", what, vaProfileStr(profile),
          vaErrorStr(status));
  return 1;
}

// The surfaces' format: 8-bit 4:2:0 where the profile decodes to it, else the first it names.
unsigned surfaceFormat(VADisplay display, VAProfile profile) {
  VAConfigAttrib attribute{.type = VAConfigAttribRTFormat};
  if (vaGetConfigAttributes(display, profile, VAEntrypointVLD, &attribute, 1) !=
          VA_STATUS_SUCCESS ||
      attribute.value == VA_ATTRIB_NOT_SUPPORTED || attribute.value == 0) {
    return VA_RT_FORMAT_YUV420;
  }
  if (attribute.value & VA_RT_FORMAT_YUV420) {
    return VA_RT_FORMAT_YUV420;
  }
  return attribute.value & -attribute.value;
}

int checkDecoding(VADisplay display, VAProfile profile) {
  VAConfigID config;
  if (auto status = vaCreateConfig(display, profile, VAEntrypointVLD, nullptr, 0, &config);
      status != VA_STATUS_SUCCESS) {
    return fail("vaCreateConfig", profile, status);
  }

  auto result = 0;
  VASurfaceID surfaces[kSurfaces];
  if (auto status = vaCreateSurfaces(display, surfaceFormat(display, profile), kWidth, kHeight,
                                     surfaces, kSurfaces, nullptr, 0);
      status != VA_STATUS_SUCCESS) {
    result = fail("vaCreateSurfaces", profile, status);
  } else {
    VAContextID context;
    if (auto status = vaCreateContext(display, config, kWidth, kHeight, VA_PROGRESSIVE, surfaces,
                                      kSurfaces, &context);
        status != VA_STATUS_SUCCESS) {
      result = fail("vaCreateContext", profile, status);
    } else {
      printf("Decoding %s: a %dx%d context with %d surfaces was created.\n", vaProfileStr(profile),
             kWidth, kHeight, kSurfaces);
      if (auto status = vaDestroyContext(display, context); status != VA_STATUS_SUCCESS) {
        result = fail("vaDestroyContext", profile, status);
      }
    }
    if (auto status = vaDestroySurfaces(display, surfaces, kSurfaces);
        status != VA_STATUS_SUCCESS) {
      result = fail("vaDestroySurfaces", profile, status);
    }
  }
  if (auto status = vaDestroyConfig(display, config); status != VA_STATUS_SUCCESS) {
    result = fail("vaDestroyConfig", profile, status);
  }
  return result;
}

// Lists each profile's entry points and checks decoding with every one that has VLD.
int report(VADisplay display) {
  std::vector<VAProfile> profiles(vaMaxNumProfiles(display));
  auto count = 0;
  if (auto status = vaQueryConfigProfiles(display, profiles.data(), &count);
      status != VA_STATUS_SUCCESS) {
    fprintf(stderr, "vainfo: vaQueryConfigProfiles failed: %s\n", vaErrorStr(status));
    return 1;
  }
  profiles.resize(count);

  std::vector<VAProfile> decoded;
  std::vector<VAEntrypoint> entrypoints(vaMaxNumEntrypoints(display));
  for (auto profile : profiles) {
    auto entrypointCount = 0;
    if (auto status =
            vaQueryConfigEntrypoints(display, profile, entrypoints.data(), &entrypointCount);
        status != VA_STATUS_SUCCESS) {
      fprintf(stderr, "vainfo: vaQueryConfigEntrypoints for %s failed: %s\n", vaProfileStr(profile),
              vaErrorStr(status));
      return 1;
    }
    for (auto index = 0; index < entrypointCount; ++index) {
      printf("%-36s: %s\n", vaProfileStr(profile), vaEntrypointStr(entrypoints[index]));
      if (entrypoints[index] == VAEntrypointVLD) {
        decoded.push_back(profile);
      }
    }
  }

  auto failures = 0;
  for (auto profile : decoded) {
    failures += checkDecoding(display, profile);
  }
  return failures ? 1 : 0;
}
} // namespace

int main(int, char *[], char *[]) {
  auto display = vaGetDisplayDesktop();
  if (!display) {
    fprintf(stderr, "vainfo: vaGetDisplayDesktop failed\n");
    return 1;
  }

  int major = 0;
  int minor = 0;
  if (auto status = vaInitialize(display, &major, &minor); status != VA_STATUS_SUCCESS) {
    printf("No VA-API driver: vaInitialize failed with %s.\n", vaErrorStr(status));
    vaTerminate(display);
    return kNoDriver;
  }
  printf("VA-API %d.%d, driver \"%s\".\n", major, minor, vaQueryVendorString(display));

  auto result = report(display);
  if (auto status = vaTerminate(display); status != VA_STATUS_SUCCESS) {
    fprintf(stderr, "vainfo: vaTerminate failed: %s\n", vaErrorStr(status));
    result = 1;
  }
  return result;
}
