/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Display version information
 * Desktop Core Application
 ****************************************/

#include <desktop.h>
#include <stdio.h>
using namespace Desktop;

int main() {
  Version ver;
  GetVersion(&ver);
  SystemInfo info;
  GetSystemInformation(&info);

  printf("\nDesktop Operating System, version %d.%d.%d", ver.major, ver.minor, ver.subminor);
  if (ver.betaStatus < VERSION_BETA_1)
    puts(" Alpha");
  else if (ver.betaStatus < VERSION_FINAL)
    puts(" Beta");

  printf("\n\nTotal memory: %dMB", info.totalMemory);
  puts("\nProcessor:    ");
  switch (info.processor) {
  case PROCESSOR_AMD_UNKNOWN:
    puts("Unknown AMD");
    break;
  case PROCESSOR_AMD_UNKNOWN_686:
    puts("Unknown AMD Athlon family");
    break;
  case PROCESSOR_AMD_UNKNOWN_786:
    puts("Unknown AMD Athlon 64 family");
    break;
  case PROCESSOR_AMD_ATHLON:
    puts("AMD Athlon");
    break;
  case PROCESSOR_AMD_DURON:
    puts("AMD Duron");
    break;
  case PROCESSOR_AMD_ATHLON_64:
    puts("AMD Athlon 64");
    break;
  case PROCESSOR_AMD_OPTERON:
    puts("AMD Opteron");
    break;

  case PROCESSOR_INTEL_UNKNOWN:
    puts("Unknown Intel");
    break;
  case PROCESSOR_INTEL_UNKNOWN_686:
    puts("Unknown Intel Pentium Pro family");
    break;
  case PROCESSOR_INTEL_UNKNOWN_786:
    puts("Unknown Intel Pentium 4 family");
    break;
  case PROCESSOR_INTEL_PENTIUM_PRO:
    puts("Intel Pentium Pro");
    break;
  case PROCESSOR_INTEL_PENTIUM_II:
    puts("Intel Pentium II");
    break;
  case PROCESSOR_INTEL_PENTIUM_III:
    puts("Intel Pentium III");
    break;
  case PROCESSOR_INTEL_PENTIUM_4:
    puts("Intel Pentium 4");
    break;

  case PROCESSOR_GENERIC_686:
    puts("Unknown 686");
    break;
  case PROCESSOR_GENERIC_UNKNOWN:
  default:
    puts("Unknown");
  }
  puts("\n\n");
}
