/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* System initialization thread
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Ps;

extern "C" void InitializeDriver(Driver* driver);

extern unsigned char* psKernel;
extern unsigned char* psKernelSymtab;
extern char* psKernelStrtab;
extern unsigned psKernelSize;
Multiboot* keMultiboot;

void Kernel::SystemInit()
{
	if (keMultiboot->mods_count < 2)
		Panic("Some drivers required for Desktop to start have not loaded");

	MultibootModule* mod = (MultibootModule*)(keMultiboot->mods_addr + 0xc0000000);
	psKernel = (unsigned char*)(mod->start + 0xc0000000);
	ElfHeader* elf = (ElfHeader*)psKernel;
	ElfSection* sec;
	sec = (ElfSection*)(psKernel + elf->shtab_offset + elf->shtab_ent_size * 6);
	unsigned strtab = (unsigned)(psKernel + sec->offset);
	for (int i = 0; i < elf->num_shs; i++)
    {
        sec = (ElfSection*)(psKernel + elf->shtab_offset + elf->shtab_ent_size * i);
		if (Runtime::CompareString(".symtab", (char*)(strtab + sec->name)))
		{
			psKernelSymtab = sec->offset + psKernel;
			psKernelSize = sec->size;
		}
		if (Runtime::CompareString(".strtab", (char*)(strtab + sec->name)))
			psKernelStrtab = (char*)(sec->offset + psKernel);
	}

	mod++;
	for (int i=1; i<keMultiboot->mods_count; i++, mod++)
		new Driver(mod->name + 0xc0000000, mod->start + 0xc0000000, mod->end - mod->start);

	Object* console = Ob::Open("/System/Devices/Console");
	console->Write("Desktop Operating System\n");
	console->Write("Copyright (C) 2003-2005 Andrew Harper\n");
	console->Write("Version 1.0 Alpha\n\n");
	console->Write("Loading...");

	while (1);

	InitializeDriver((Driver*)(new Object("/System/Drivers/Keyboard")));

	Ob::ChangeDirectory("/Floppy Disk/Desktop/System");
	new Driver("/Floppy Disk/Desktop/Drivers/Keyboard");
	new Process("/Floppy Disk/Desktop/System/Init");
	if (Ps::GetError() != OK)
		console->Write("\n\nCould not load 'Init'. System halted.");
}

void Kernel::Breakpoint()
{
}

/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Keyboard driver
* Desktop Core Component
****************************************/


#define	RAW3_LEFT_CTRL		0x11
#define	RAW3_LEFT_SHIFT		0x12
#define	RAW3_CAPS_LOCK		0x14
#define	RAW3_LEFT_ALT		0x19
#define	RAW3_RIGHT_ALT		0x39
#define	RAW3_RIGHT_CTRL		0x58
#define	RAW3_RIGHT_SHIFT	0x59
#define	RAW3_SCROLL_LOCK	0x5F
#define	RAW3_NUM_LOCK		0x76
#define	RAW3_DEL		0x64
#define	KEY_F1		0x80
#define	KEY_F2		(KEY_F1 + 1)
#define	KEY_F3		(KEY_F2 + 1)
#define	KEY_F4		(KEY_F3 + 1)
#define	KEY_F5		(KEY_F4 + 1)
#define	KEY_F6		(KEY_F5 + 1)
#define	KEY_F7		(KEY_F6 + 1)
#define	KEY_F8		(KEY_F7 + 1)
#define	KEY_F9		(KEY_F8 + 1)
#define	KEY_F10		(KEY_F9 + 1)
#define	KEY_F11		(KEY_F10 + 1)
#define	KEY_F12		(KEY_F11 + 1)
/* cursor keys */
#define	KEY_INS		0x90
#define	KEY_DEL		(KEY_INS + 1)
#define	KEY_HOME	(KEY_DEL + 1)
#define	KEY_END		(KEY_HOME + 1)
#define	KEY_PGUP	(KEY_END + 1)
#define	KEY_PGDN	(KEY_PGUP + 1)
#define	KEY_LFT		(KEY_PGDN + 1)
#define	KEY_UP		(KEY_LFT + 1)
#define	KEY_DN		(KEY_UP + 1)
#define	KEY_RT		(KEY_DN + 1)
/* print screen/sys rq and pause/break */
#define	KEY_PRNT	(KEY_RT + 1)
#define	KEY_PAUSE	(KEY_PRNT + 1)
/* these return a value but they could also act as additional meta keys */
#define	KEY_LWIN	(KEY_PAUSE + 1)
#define	KEY_RWIN	(KEY_LWIN + 1)
#define	KEY_MENU	(KEY_RWIN + 1)

/* "meta bits"
0x0100 is reserved for non-ASCII keys, so start with 0x200 */
#define	KBD_META_ALT	0x0200	/* Alt is pressed */
#define	KBD_META_CTRL	0x0400	/* Ctrl is pressed */
#define	KBD_META_SHIFT	0x0800	/* Shift is pressed */
#define	KBD_META_ANY	(KBD_META_ALT | KBD_META_CTRL | KBD_META_SHIFT)
#define	KBD_META_CAPS	0x1000	/* CapsLock is on */
#define	KBD_META_NUM	0x2000	/* NumLock is on */
#define	KBD_META_SCRL	0x4000	/* ScrollLock is on */

typedef struct
{
	Queue* queue;
	bool caps;
	bool escaped;
	bool num;
	bool scrl;
	bool shift;
} KeyboardInfo;

Device* console;
Driver* drv;
KeyboardInfo* info;

extern "C" void AddDevice();
extern "C" void KeyboardInterruptHandler();
extern "C" void WritePort(unsigned adr, unsigned data);
extern "C" int ReadPort();
extern "C" int WritePortAndWait(unsigned val);
extern "C" int ScancodeToChar(unsigned code);
extern "C" void SetLights(bool num, bool caps, bool scrl);


extern "C" void InitializeDriver(Driver* driver)
{
	console = (Device*)Ob::Open("/System/Devices/Console");
	drv = driver;
	AddDevice();
}

extern "C" void AddDevice()
{

	Device* dev = new Device("/System/Devices/Keyboard", drv);
	dev->extra = new KeyboardInfo;
	//info = (KeyboardInfo*)(dev->extra);

	/*info->queue = new Queue();
	info->escaped = false;
	info->caps = false;
	info->num = false;
	info->scrl = false;
	info->shift = false;*/

	
	while (ReadPort() != -1);
	if (WritePortAndWait(0xF5) != 0)
		return;
	while (1);
	WritePort(0x64, 0x60);
	WritePort(0x60, 0x65);
	if (WritePortAndWait(0xF0) != 0)
		return;
	if (WritePortAndWait(2) != 0)
		return;
	if (WritePortAndWait(0xF4) != 0)
		return;

	while (1);

	Io::RegisterInterrupt(33, &KeyboardInterruptHandler);
	SetLights(info->num, info->caps, info->scrl);
}

void KeyboardInterruptHandler()
{
	unsigned scancode = IoReadPort(0x60);
	scancode = ScancodeToChar(scancode);
	if (scancode)
		info->queue->Enqueue(new GenericItem(scancode));
}

/*extern "C" Status Read(Object* device, unsigned char* buffer, int start, int length)
{
	char key;
	int i=0;

	while (true)
	{
		while (info->queue->IsEmpty());
		key = ((GenericItem*)info->queue->Dequeue())->value;
		if (key > 31 && key < 127)
		{
			buffer[i++] = key;
			console->Control(CONSOLE_WRITE_CHARACTER, key);
		}
		if (key == '\n')
		{
			buffer[i] = 0;
			console->Write("\n");
			return OK;
		}
		if (key == 8)
		{
			if (i > 0)
			{
				i--;
				console->Control(CONSOLE_WRITE_CHARACTER, 8);
			}
		}
	}
}*/

void WritePort(unsigned adr, unsigned data)
{
	unsigned long timeout;
	unsigned stat;

	for (timeout = 500000L; timeout != 0; timeout--)
	{
		stat = IoReadPort(0x64);
		if ((stat & 0x02) == 0)
			break;
	}
	if(timeout == 0)
		return;
	IoWritePort(adr, data);
}

int ReadPort()
{
	unsigned long timeout;
	unsigned stat, data;

	for(timeout = 500000L; timeout != 0; timeout--)
	{
		stat = IoReadPort(0x64);
		if(stat & 0x01)
		{
			data = IoReadPort(0x60);
			if ((stat & 0xC0) == 0)
				return data;
		}
	}
	return -1;
}

int WritePortAndWait(unsigned val)
{
	int got;

	WritePort(0x60, val);
	got = ReadPort();
	if(got != 0xFA)
		return -1;
	return 0;
}

int ScancodeToChar(unsigned code)
{
	static const unsigned char map[] =
	{
/* 00 */0,	0x1B,	'1',	'2',	'3',	'4',	'5',	'6',
/* 08 */'7',	'8',	'9',	'0',	'-',	'=',	'\b',	'\t',
/* 10 */'q',	'w',	'e',	'r',	't',	'y',	'u',	'i',
/* 1Dh is left Ctrl */
/* 18 */'o',	'p',	'[',	']',	'\n',	0,	'a',	's',
/* 20 */'d',	'f',	'g',	'h',	'j',	'k',	'l',	';',
/* 2Ah is left Shift */
/* 28 */'\'',	'`',	0,	'\\',	'z',	'x',	'c',	'v',
/* 36h is right Shift */
/* 30 */'b',	'n',	'm',	',',	'.',	'/',	0,	0,
/* 38h is left Alt, 3Ah is Caps Lock */
/* 38 */0,	' ',	0,	KEY_F1,	KEY_F2,	KEY_F3,	KEY_F4,	KEY_F5,
/* 45h is Num Lock, 46h is Scroll Lock */
/* 40 */KEY_F6,	KEY_F7,	KEY_F8,	KEY_F9,	KEY_F10,0,	0,	KEY_HOME,
/* 48 */KEY_UP,	KEY_PGUP,'-',	KEY_LFT,'5',	KEY_RT,	'+',	KEY_END,
/* 50 */KEY_DN,	KEY_PGDN,KEY_INS,KEY_DEL,0,	0,	0,	KEY_F11,
/* 58 */KEY_F12
	};
	static const unsigned char shift_map[] =
	{
/* 00 */0,	0x1B,	'!',	'@',	'#',	'$',	'%',	'^',
/* 08 */'&',	'*',	'(',	')',	'_',	'+',	'\b',	'\t',
/* 10 */'Q',	'W',	'E',	'R',	'T',	'Y',	'U',	'I',
/* 1Dh is left Ctrl */
/* 18 */'O',	'P',	'{',	'}',	'\n',	0,	'A',	'S',
/* 20 */'D',	'F',	'G',	'H',	'J',	'K',	'L',	':',
/* 2Ah is left Shift */
/* 28 */'"',	'~',	0,	'|',	'Z',	'X',	'C',	'V',
/* 36h is right Shift */
/* 30 */'B',	'N',	'M',	'<',	'>',	'?',	0,	0,
/* 38h is left Alt, 3Ah is Caps Lock */
/* 38 */0,	' ',	0,	KEY_F1,	KEY_F2,	KEY_F3,	KEY_F4,	KEY_F5,
/* 45h is Num Lock, 46h is Scroll Lock */
/* 40 */KEY_F6,	KEY_F7,	KEY_F8,	KEY_F9,	KEY_F10,0,	0,	KEY_HOME,
/* 48 */KEY_UP,	KEY_PGUP,'-',	KEY_LFT,'5',	KEY_RT,	'+',	KEY_END,
/* 50 */KEY_DN,	KEY_PGDN,KEY_INS,KEY_DEL,0,	0,	0,	KEY_F11,
/* 58 */KEY_F12
	};

	if (info->escaped)
	{
		info->escaped = false;
		switch (code)
		{
		case 0x1c:
			return '\n';
		}
		return 0;
	}
	else if (code == 0xe0)
	{
		info->escaped = true;
		return 0;
	}
	else
	{
		switch (code)
		{
		case 0x2a:
		case 0x36:
			info->shift = true;
			return 0;
		case 0xaa:
		case 0xb6:
			info->shift = false;
			return 0;
		case 0x3a:
			info->caps = !info->caps;
			SetLights(info->num, info->caps, info->scrl);
			return 0;
		case 0x45:
			info->num = !info->num;
			SetLights(info->num, info->caps, info->scrl);
			return 0;
		case 0x46:
			info->scrl = !info->scrl;
			SetLights(info->num, info->caps, info->scrl);
			return 0;
		}
		if (code & 0x80)
			return 0;
		if (info->shift && !info->caps)
			return shift_map[code];
		if (!info->shift && !info->caps)
			return map[code];

		char temp = map[code];
		if (!info->shift && info->caps)
		{
			if (temp >= 'a' && temp <= 'z')
				return shift_map[code];
			else
				return map[code];
		}
		if (info->shift && info->caps)
		{
			if (temp >= 'a' && temp <= 'z')
				return temp;
			else
				return shift_map[code];
		}
	}
}

void SetLights(bool num, bool caps, bool scrl)
{
	WritePort(0x60, 0xED);
	WritePort(0x60, scrl | (num * 2) | (caps * 4));
}
