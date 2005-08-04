/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Floppy disk driver
* Desktop Core Component
****************************************/
/*
#include <kernel.h>
using namespace Kernel;

volatile bool ioDone;
bool motor;
int mtick;
int tmout;

void FloppyDone()
{
	ioDone = true;
}

Floppy::Floppy(char* name)
: Device(name)
{
	dma = (void*)0xC0010000;
	new Thread(&TimerHandler);
	Reset();
	Send(0x10);
	Get();
}

void Floppy::TimerHandler()
{
	while (true)
	{
		Ps::Sleep(55);
		if (tmout)
			--tmout;
		if (mtick > 0)
			--mtick;
		else if (!mtick && motor)
		{
			IoWritePort(0x3f2, 0x0c);
			motor = false;
		}
	}
}

void Floppy::Reset()
{
	mtick = 0;
	motor = false;
	
	IoWritePort(0x3f2,0);
	IoWritePort(0x3f4,0);
	IoWritePort(0x3f2, 0x0c);
	ioDone = true;
	Wait(true);

	Send(0x03);
	Send(0xdf);
	Send(0x02);
	Seek(1);
	Recalibrate();
	dchange = false;
}

bool Floppy::Wait(bool sense)
{
	tmout = 18;
	while (!ioDone && tmout);
   
	statsz = 0;
	while ((statsz < 7) && (IoReadPort(0x3f4) & (1<<4)))
		status[statsz++] = Get();

	if (sense)
	{
		Send(0x08);
		sr0 = Get();
		fdc_track = Get();
	}
	ioDone = false;
   
	if (!tmout)
	{
		if (IoReadPort(0x3f7) & 0x80)
			dchange = true;      
		return false;
	}
	else
		return true;
}

void Floppy::Send(int byte)
{
	volatile int msr;
	int tmo;
	   
	for (tmo=0; tmo<128; tmo++)
	{
		msr = IoReadPort(0x3f4);
		if ((msr & 0xc0) == 0x80)
		{
			IoWritePort(0x3f5, byte);
			return;
		}
		IoReadPort(0x80);
	}
}

int Floppy::Get()
{
	volatile int msr;
	int tmo;
	   
	for (tmo=0; tmo<128; tmo++)
	{
		msr = IoReadPort(0x3f4);
		if ((msr & 0xd0) == 0xd0)
			return IoReadPort(0x3f5);
		IoReadPort(0x80);
	}
	return -1;
}

bool Floppy::Seek(int track)
{
	if (fdc_track == track)
		return true;
	MotorOn();
	   
	Send(0x0f);
	Send(0);
	Send(track);
	if (!Wait(true))
		return false;
	Ps::Sleep(15);
	MotorOff();
	   
	if ((sr0 != 0x20) || (fdc_track != track))
		return false;
	else
		return true;
}

void Floppy::MotorOn()
{
	if (!motor)
	{
		mtick = -1;
		IoWritePort(0x3f2, 0x1c);
		Ps::Sleep(500);
		motor = true;
	}
}

void Floppy::MotorOff()
{
	if (motor)
		mtick = 36;
}

void Floppy::Recalibrate()
{
	MotorOn();
	Send(0x07);
	Send(0);
	Wait(true);	
	MotorOff();
}

bool Floppy::Read(int block, unsigned char* buffer)
{
	return ReadWrite(block, buffer, true);
}

bool Floppy::Write(int block, unsigned char* buffer)
{
	return ReadWrite(block, buffer, false);
}

bool Floppy::ReadWrite(int block, unsigned char* buffer, bool read)
{
	int head, track, sector, tries, i;

	BlockToHTS(block, &head, &track, &sector);
	MotorOn();
	if (!read && buffer)
		Memory::Copy(buffer, dma, 512);
	   
	for (tries=0; tries<3; tries++)
	{
		if (IoReadPort(0x3f7) & 0x80)
		{
			dchange = true;
			Seek(1);
			Recalibrate();
			MotorOff();
			return false;
		}
	         
		if (!Seek(track))
		{
			MotorOff();
			return false;
		}
	      
		IoWritePort(0x3f7, 0);
	      
		if (read)
		{
			DMAtransfer(2, (long)dma & 0xFFFFFF, 512, false);
			Send(0xe6);
		}
		else
		{
			DMAtransfer(2, (long)dma & 0xFFFFFF, 512, true);
			Send(0xc5);
		}
	      
		Send(head << 2);
		Send(track);
		Send(head);
		Send(sector);
		Send(2);
		Send(18);
		Send(0x1b);
		Send(0xff);
	      
		if (!Wait(false))
			return false;
			  
		if ((status[0] & 0xc0) == 0)
			break;
	   
		Recalibrate();
	}
	   
	MotorOff();

	if (read && buffer)
		Memory::Copy(dma, buffer, 512);

	return (tries != 3);
}

void Floppy::BlockToHTS(int block, int* head, int* track, int* sector)
{
   *head = (block % (18 * 2)) / (18);
   *track = block / (18 * 2);
   *sector = block % 18 + 1;
}

void Floppy::DMAtransfer(int channel, long physaddr, int length, bool read)
{
	long page, offset;
	const static DmaChannel dmainfo[] = {
	{ 0x87, 0x00, 0x01 },
	{ 0x83, 0x02, 0x03 },
	{ 0x81, 0x04, 0x05 },
	{ 0x82, 0x06, 0x07 }
	};
	
	page = physaddr >> 16;
	offset = physaddr & 0xffff;
	length -= 1;

	Io::DisableInterrupts();
	IoWritePort(0x0a, channel | 4);
	IoWritePort(0x0c, 0);
	IoWritePort(0x0b, (read ? 0x48 : 0x44) + channel);
	IoWritePort(dmainfo[channel].page, page);
	IoWritePort(dmainfo[channel].offset, offset & 0xff);
	IoWritePort(dmainfo[channel].offset, offset >> 8);
	IoWritePort(dmainfo[channel].length, length & 0xff);
	IoWritePort(dmainfo[channel].length, length >> 8);
	IoWritePort(0x0a, channel);
	Io::EnableInterrupts();
}
*/
