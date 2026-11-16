// What PDFium's sources ask Chromium's build/build_config.h, which the PDFium checkout does not
// include, answered for DesktopOS: a POSIX system taken as Linux, so PDFium's Linux platform layer
// finds fonts in the folders FPDF_InitLibraryWithConfig names, and the processor and compiler as
// Chromium's header works them out. See ../README.md.
#ifndef BUILD_BUILD_CONFIG_H_
#define BUILD_BUILD_CONFIG_H_

#include "build/buildflag.h"

#define BUILDFLAG_INTERNAL_IS_LINUX() (1)
#define BUILDFLAG_INTERNAL_IS_POSIX() (1)
#define BUILDFLAG_INTERNAL_IS_ANDROID() (0)
#define BUILDFLAG_INTERNAL_IS_APPLE() (0)
#define BUILDFLAG_INTERNAL_IS_CHROMEOS() (0)
#define BUILDFLAG_INTERNAL_IS_FUCHSIA() (0)
#define BUILDFLAG_INTERNAL_IS_IOS() (0)
#define BUILDFLAG_INTERNAL_IS_MAC() (0)
#define BUILDFLAG_INTERNAL_IS_WIN() (0)

#if defined(__clang__) || defined(__GNUC__)
#define COMPILER_GCC 1
#else
#error "PDFium is built here with Clang"
#endif

#if defined(__x86_64__)
#define ARCH_CPU_X86_FAMILY 1
#define ARCH_CPU_X86_64 1
#elif defined(__aarch64__)
#define ARCH_CPU_ARM_FAMILY 1
#define ARCH_CPU_ARM64 1
#else
#error "A processor DesktopOS does not build for"
#endif
#define ARCH_CPU_64_BITS 1
#define ARCH_CPU_LITTLE_ENDIAN 1

#if __WCHAR_MAX__ > 0xffff
#define WCHAR_T_IS_32_BIT
#else
#define WCHAR_T_IS_16_BIT
#endif

#endif // BUILD_BUILD_CONFIG_H_
