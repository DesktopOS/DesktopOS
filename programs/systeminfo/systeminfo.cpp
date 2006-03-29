/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Display version information
* Desktop Core Application
****************************************/

#include <desktop.h>
using namespace Desktop;

int main()
{
	Version ver;
	GetVersion(&ver);
	SystemInfo info;
	GetSystemInformation(&info);
	char buf[32];

	Object* c = Open("/System/Devices/Console");
	c->Write("\nDesktop Operating System, version ");
	ToString(ver.major, buf);
	c->Write(buf);
	c->Write(".");
	ToString(ver.minor, buf);
	c->Write(buf);
	c->Write(".");
	ToString(ver.minor, buf);
	c->Write(buf);

	if (ver.betaStatus < VERSION_BETA_1)
		c->Write(" Alpha");
	else if (ver.betaStatus < VERSION_FINAL)
		c->Write(" Beta");

	c->Write("\n\nTotal memory: ");
	ToString(info.totalMemory, buf);
	c->Write(buf);
	c->Write(" MB\nProcessor:    ");
	switch (info.processor)
	{
	case PROCESSOR_AMD_UNKNOWN:
		c->Write("Unknown AMD");
		break;
	case PROCESSOR_AMD_UNKNOWN_686:
		c->Write("Unknown AMD Athlon family");
		break;
	case PROCESSOR_AMD_UNKNOWN_786:
		c->Write("Unknown AMD Athlon 64 family");
		break;
	case PROCESSOR_AMD_ATHLON:
		c->Write("AMD Athlon");
		break;
	case PROCESSOR_AMD_DURON:
		c->Write("AMD Duron");
		break;
	case PROCESSOR_AMD_ATHLON_64:
		c->Write("AMD Athlon 64");
		break;
	case PROCESSOR_AMD_OPTERON:
		c->Write("AMD Opteron");
		break;

	case PROCESSOR_INTEL_UNKNOWN:
		c->Write("Unknown Intel");
		break;
	case PROCESSOR_INTEL_UNKNOWN_686:
		c->Write("Unknown Intel Pentium Pro family");
		break;
	case PROCESSOR_INTEL_UNKNOWN_786:
		c->Write("Unknown Intel Pentium 4 family");
		break;
	case PROCESSOR_INTEL_PENTIUM_PRO:
		c->Write("Intel Pentium Pro");
		break;
	case PROCESSOR_INTEL_PENTIUM_II:
		c->Write("Intel Pentium II");
		break;
	case PROCESSOR_INTEL_PENTIUM_III:
		c->Write("Intel Pentium III");
		break;
	case PROCESSOR_INTEL_PENTIUM_4:
		c->Write("Intel Pentium 4");
		break;

	case PROCESSOR_GENERIC_686:
		c->Write("Unknown 686");
		break;
	case PROCESSOR_GENERIC_UNKNOWN:
	default:
		c->Write("Unknown");
	}
	c->Write("\n\n");
}
