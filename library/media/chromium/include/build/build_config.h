// Chromium's build flags, as the system's build of its media code sets them: an operating system
// that is none of those Chromium names.
#pragma once

#define BUILDFLAG(flag) (BUILDFLAG_##flag())
#define BUILDFLAG_IS_CHROMEOS() 0
#define BUILDFLAG_IS_LINUX() 0
#define BUILDFLAG_IS_WIN() 0
#define BUILDFLAG_IS_MAC() 0
#define BUILDFLAG_IS_APPLE() 0
#define BUILDFLAG_IS_ANDROID() 0
#define BUILDFLAG_IS_FUCHSIA() 0
#define BUILDFLAG_IS_IOS() 0
#define BUILDFLAG_IS_POSIX() 1
#define BUILDFLAG_USE_CRAS() 0
