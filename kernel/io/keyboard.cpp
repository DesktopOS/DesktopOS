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
Console* Keyboard::console;

void Keyboard::InitializeDriver()
{
	new Keyboard("/Devices/Keyboard");
}

Keyboard::Keyboard(char* name)
: Device(name)
{
	queue = new Queue();
	port = (Port*)Ob::Open("/Devices/Port");
	console = (Console*)Ob::Open("/Devices/Console");
	while(ReadPort() != -1);
	if (WritePortAndWait(0xF5) != 0)
		return;
/* disable PS/2 mouse, set SYS bit, and Enable Keyboard Interrupt... */
	WritePort(0x64, 0x60);
/* ...and either disable or enable AT-to-XT keystroke conversion */
	WritePort(0x60, 0x25);
/* program desired scancode set */
	if(WritePortAndWait(0xF0) != 0)
		return;
	if(WritePortAndWait(3) != 0)
		return;
/* we want all keys to return both a make code (when pressed)
and a break code (when released -- scancode set 3 only) */
	if (WritePortAndWait(0xFA) != 0)
		return;
/* set typematic delay and rate */
	if (WritePortAndWait(0xF3) != 0)
		return;
	if (WritePortAndWait(0x70) != 0)
		return;
/* enable keyboard */
	if (WritePortAndWait(0xF4) != 0)
		return;
	Io::AddInterrupt(33, &irq1, Ring0);
}

void KeyboardInterruptHandler()
{
	unsigned scancode = Kernel::Keyboard::port->Read(0x60);
	Kernel::Keyboard::queue->Enqueue(new Item(scancode));
}

Status Keyboard::Read(char* buffer)
{
	char key;
	int i=0;
	while (true)
	{
		while (queue->IsEmpty());
		key = ScancodeToChar(((Item*)queue->Dequeue())->value);
		if (key > 31 && key < 127)
		{
			buffer[i++] = key;
			console->WriteChar(key);
		}
		if (key == 13)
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
				console->WriteChar(8);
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
/* 00 */0,	0,	0,	0,	0,	0,	0,	KEY_F1,
/* 08 */0x1B,	0,	0,	0,	0,	0x09,	'`',	KEY_F2,
/* 11 is left Ctrl; 12 is left Shift; 14 is CapsLock */
/* 10 */0,	0,	0,	0,	0,	'q',	'1',	KEY_F3,
/* 19 is left Alt */
/* 18 */0,	0,	'z',	's',	'a',	'w',	'2',	KEY_F4,
/* 20 */0,	'c',	'x',	'd',	'e',	'4',	'3',	KEY_F5,
/* 28 */0,	' ',	'v',	'f',	't',	'r',	'5',	KEY_F6,
/* 30 */0,	'n',	'b',	'h',	'g',	'y',	'6',	KEY_F7,
/* 39 is right Alt */
/* 38 */0,	0,	'm',	'j',	'u',	'7',	'8',	KEY_F8,
/* 40 */0,	',',	'k',	'i',	'o',	'0',	'9',	KEY_F9,
/* 48 */0,	'.',	'/',	'l',	';',	'p',	'-',	KEY_F10,
/* 50 */0,	0,	'\'',	0,	'[',	'=',	KEY_F11,KEY_PRNT,
/* 58 is right Ctrl; 59 is right Shift; 5F is Scroll Lock */
/* 58 */0,	0,	0x0D,	']',	'\\',	0,	KEY_F12,0,
/* 60 */KEY_DN,	KEY_LFT,KEY_PAUSE,KEY_UP,KEY_DEL,KEY_END,0x08,	KEY_INS,
/* 68 */0,	'1',	KEY_RT,	'4',	'7',	KEY_PGDN,KEY_HOME,KEY_PGUP,
/* 76 is Num Lock */
/* 70 */'0',	'.',	'2',	'5',	'6',	'8',	0,	'/',
/* 78 */0,	0x0D,	'3',	0,	'+',	'9',	'*',	0,
/* 80 */0,	0,	0,	0,	'-',	0,	0,	0,
/* 88 */0,	0,	0,	KEY_LWIN,KEY_RWIN,KEY_MENU,0,	0
	};
	static const unsigned char shift_map[] =
	{
/* 00 */0,	0,	0,	0,	0,	0,	0,	KEY_F1,
/* 08 */0x1B,	0,	0,	0,	0,	0x09,	'~',	KEY_F2,
/* 10 */0,	0,	0,	0,	0,	'Q',	'!',	KEY_F3,
/* 18 */0,	0,	'Z',	'S',	'A',	'W',	'@',	KEY_F4,
		/* 20 */0,	'C',	'X',	'D',	'E',	'4',	'#',	KEY_F5,
/* 28 */0,	' ',	'V',	'F',	'T',	'R',	'%',	KEY_F6,
/* 30 */0,	'N',	'B',	'H',	'G',	'Y',	'^',	KEY_F7,
/* 38 */0,	0,	'M',	'J',	'U',	'&',	'*',	KEY_F8,
/* 40 */0,	'<',	'K',	'I',	'O',	')',	'(',	KEY_F9,
		/* 48 */0,	'>',	'?',	'L',	':',	'P',	'_',	KEY_F10,
/* 50 */0,	0,	'\'',	0,	'[',	'+',	KEY_F11,KEY_PRNT,
		/* 58 */0,	0,	0x0D,	'}',	'|',	0,	KEY_F12,0,
/* 60 */KEY_DN,	KEY_LFT,KEY_PAUSE,KEY_UP,KEY_DEL,KEY_END,0x08,	KEY_INS,
/* 68 */0,	KEY_END,KEY_RT,	KEY_LFT,KEY_HOME,KEY_PGDN,KEY_HOME,KEY_PGUP,
/* 70 */KEY_INS,KEY_DEL,KEY_DN,	'5',	KEY_RT,	KEY_UP,	0,	'/',
/* 78 */0,	0x0D,	KEY_PGDN,0,	'+',	KEY_PGUP,'*',	0,
/* 80 */0,	0,	0,	0,	'-',	0,	0,	0,
/* 88 */0,	0,	0,	KEY_LWIN,KEY_RWIN,KEY_MENU,0,	0
	};
	static unsigned saw_break_code, kbd_status;
/**/
	unsigned temp;

/* check for break code (i.e. a key is released) */
	if(code == 0xF0)
	{
		saw_break_code = 1;
		return -1;
	}
/* the only break codes we're interested in are Shift, Ctrl, Alt */
	if(saw_break_code)
	{
		if(code == RAW3_LEFT_ALT || code == RAW3_RIGHT_ALT)
			kbd_status &= ~KBD_META_ALT;
		else if(code == RAW3_LEFT_CTRL || code == RAW3_RIGHT_CTRL)
			kbd_status &= ~KBD_META_CTRL;
		else if(code == RAW3_LEFT_SHIFT || code == RAW3_RIGHT_SHIFT)
			kbd_status &= ~KBD_META_SHIFT;
		saw_break_code = 0;
		return -1;
	}
/* it's a make code: check the "meta" keys, as above */
	if(code == RAW3_LEFT_ALT || code == RAW3_RIGHT_ALT)
	{
		kbd_status |= KBD_META_ALT;
		return -1;
	}
	if(code == RAW3_LEFT_CTRL || code == RAW3_RIGHT_CTRL)
	{
		kbd_status |= KBD_META_CTRL;
		return -1;
	}
	if(code == RAW3_LEFT_SHIFT || code == RAW3_RIGHT_SHIFT)
	{
		kbd_status |= KBD_META_SHIFT;
		return -1;
	}
/* Scroll Lock, Num Lock, and Caps Lock set the LEDs. These keys
have on-off (toggle or XOR) action, instead of momentary action */
	if(code == RAW3_SCROLL_LOCK)
	{
		kbd_status ^= KBD_META_SCRL;
		goto LEDS;
	}
	if(code == RAW3_NUM_LOCK)
	{
		kbd_status ^= KBD_META_NUM;
		goto LEDS;
	}
	if(code == RAW3_CAPS_LOCK)
	{
		kbd_status ^= KBD_META_CAPS;
LEDS:	WritePort(0x60, 0xED);	/* "set LEDs" command */
		temp = 0;
		if(kbd_status & KBD_META_SCRL)
			temp |= 1;
		if(kbd_status & KBD_META_NUM)
			temp |= 2;
		if(kbd_status & KBD_META_CAPS)
			temp |= 4;
		WritePort(0x60, temp);	/* bottom 3 bits set LEDs */
		return -1;
	}
/* no conversion if Alt pressed */
	if(kbd_status & KBD_META_ALT)
		return code;
/* convert A-Z[\]^_ to control chars */
	if(kbd_status & KBD_META_CTRL)
	{
		if(code >= sizeof(map) / sizeof(map[0]))
			return -1;
		temp = map[code];
		if(temp >= 'a' && temp <= 'z')
			return temp - 'a';
		if(temp >= '[' && temp <= '_')
			return temp - '[' + 0x1B;
		return -1;
	}
/* convert raw scancode to ASCII */
	if(kbd_status & KBD_META_SHIFT)
	{
/* ignore invalid scan codes */
		if(code >= sizeof(shift_map) / sizeof(shift_map[0]))
			return -1;
		temp = shift_map[code];
/* defective keyboard? non-US keyboard? more than 104 keys? */
		if(temp == 0)
			return -1;
/* caps lock? */
		if(kbd_status & KBD_META_CAPS)
		{
			if(temp >= 'A' && temp <= 'Z')
				temp = map[code];
		}
	}
	else
	{
		if(code >= sizeof(map) / sizeof(map[0]))
			return -1;
		temp = map[code];
		if(temp == 0)
			return -1;
		if(kbd_status & KBD_META_CAPS)
		{
			if(temp >= 'a' && temp <= 'z')
				temp = shift_map[code];
		}
	}
	return temp;
}

Status Keyboard::Control(int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
{
	switch (code)
	{
	default:
		return NOT_IMPLEMENTED;
	}
}
