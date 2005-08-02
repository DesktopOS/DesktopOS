/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Keyboard driver
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

Queue* Keyboard::queue;
Port* Keyboard::port;
Device* Keyboard::console;
bool Keyboard::caps;
bool Keyboard::escaped;
bool Keyboard::num;
bool Keyboard::scrl;
bool Keyboard::shift;

void Keyboard::InitializeDriver()
{
	new Keyboard("/System/Devices/Keyboard");
}

Keyboard::Keyboard(char* name)
: Device(name)
{
	queue = new Queue();
	escaped = false;
	caps = false;
	num = false;
	scrl = false;
	shift = false;
	port = (Port*)Ob::Open("/System/Devices/Port");
	console = (Device*)Ob::Open("/System/Devices/Console");
	while (ReadPort() != -1);
	if (WritePortAndWait(0xF5) != 0)
		return;
	WritePort(0x64, 0x60);
	WritePort(0x60, 0x65);
	if (WritePortAndWait(0xF0) != 0)
		return;
	if (WritePortAndWait(2) != 0)
		return;
	if (WritePortAndWait(0xF4) != 0)
		return;

	Io::AddInterrupt(33, &irq1, Ring0);
	SetLights(num, caps, scrl);
}

void KeyboardInterruptHandler()
{
	unsigned scancode = Kernel::Keyboard::port->Read(0x60);
	scancode = Keyboard::ScancodeToChar(scancode);
	if (scancode)
		Kernel::Keyboard::queue->Enqueue(new GenericItem(scancode));
}

Status Keyboard::Read(unsigned char* buffer, int start, int length)
{
	char key;
	int i=0;
	while (true)
	{
		while (queue->IsEmpty());
		key = ((GenericItem*)queue->Dequeue())->value;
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
}

void Keyboard::WritePort(unsigned adr, unsigned data)
{
	unsigned long timeout;
	unsigned stat;

	for (timeout = 500000L; timeout != 0; timeout--)
	{
		stat = port->Read(0x64);
		if ((stat & 0x02) == 0)
			break;
	}
	if(timeout == 0)
		return;
	port->Write(adr, data);
}

int Keyboard::ReadPort()
{
	unsigned long timeout;
	unsigned stat, data;

	for(timeout = 500000L; timeout != 0; timeout--)
	{
		stat = port->Read(0x64);
		if(stat & 0x01)
		{
			data = port->Read(0x60);
			if ((stat & 0xC0) == 0)
				return data;
		}
	}
	return -1;
}

int Keyboard::WritePortAndWait(unsigned val)
{
	int got;

	WritePort(0x60, val);
	got = ReadPort();
	if(got != 0xFA)
		return -1;
	return 0;
}

int Keyboard::ScancodeToChar(unsigned code)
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

	if (escaped)
	{
		escaped = false;
		switch (code)
		{
		case 0x1c:
			return '\n';
		}
		return 0;
	}
	else if (code == 0xe0)
	{
		escaped = true;
		return 0;
	}
	else
	{
		switch (code)
		{
		case 0x2a:
		case 0x36:
			shift = true;
			return 0;
		case 0xaa:
		case 0xb6:
			shift = false;
			return 0;
		case 0x3a:
			caps = !caps;
			SetLights(num, caps, scrl);
			return 0;
		case 0x45:
			num = !num;
			SetLights(num, caps, scrl);
			return 0;
		case 0x46:
			scrl = !scrl;
			SetLights(num, caps, scrl);
			return 0;
		}
		if (code & 0x80)
			return 0;
		if (shift && !caps)
			return shift_map[code];
		if (!shift && !caps)
			return map[code];

		char temp = map[code];
		if (!shift && caps)
		{
			if (temp >= 'a' && temp <= 'z')
				return shift_map[code];
			else
				return map[code];
		}
		if (shift && caps)
		{
			if (temp >= 'a' && temp <= 'z')
				return temp;
			else
				return shift_map[code];
		}
	}
}

void Keyboard::SetLights(bool num, bool caps, bool scrl)
{
	WritePort(0x60, 0xED);
	WritePort(0x60, scrl | (num * 2) | (caps * 4));
}

Status Keyboard::Control(int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
{
	switch (code)
	{
	default:
		return NOT_IMPLEMENTED;
	}
}
