/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Floppy disk driver
* Desktop Core Component
****************************************/

#include <io.h>
#include <ob.h>
#include <const.h>
#include <ps.h>
#include <mm.h>
#include <ke.h>
#include <rtl.h>
using namespace Kernel;

volatile bool ioDone;
bool motor;
int mtick;
int tmout;
Port* p;

void FloppyDone()
{
	Console* c = (Console*)Ob::Open("/Devices/Console");
	c->WriteLine("ioDone");
	ioDone = true;
}

Floppy::Floppy(char* name)
: Device(name)
{
	p = (Port*)Ob::Open("/Devices/Port");
	dma = (void*)0xC0010000;
	new Thread(&TimerHandler);
	Reset();
	Send(0x10);
	Get();
}

void Floppy::TimerHandler()
{
	char buf[32];
	Console* c = (Console*)Ob::Open("/Devices/Console");
	while (true)
	{
		Process::Sleep(20);
		if (tmout)
			--tmout;
		/*Runtime::ToString(tmout, buf);
		Runtime::ConcatenateString(buf, " ");
		c->Write(buf);*/
		if (mtick > 0)
			--mtick;
		else if (!mtick && motor)
		{
			p->Write(0x3f2, 0x0c);
			motor = false;
		}
	}
}

void Floppy::Reset()
{
	mtick = 0;
	motor = false;
	ioDone = false;

	p->Write(0x3f2,0);
	p->Write(0x3f2,0x0c);
	while ((p->Read(0x3f4) & 0x80) == 0);

	Send(0x03);
	Send(0xdf);
	Send(0x02);
	Recalibrate();
	fdc_track = 0;
	dchange = false;
}

bool Floppy::Wait(bool sense)
{
	Console* c = (Console*)Ob::Open("/Devices/Console");
	tmout = 18;
	while (!ioDone && tmout);
   
	statsz = 0;
	while ((statsz < 7) && (p->Read(0x3f4) & (1<<4)))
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
		c->WriteLine("WAIT");
		if (p->Read(0x3f7) & 0x80)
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
		msr = p->Read(0x3f4);
		if ((msr & 0xc0) == 0x80)
		{
			p->Write(0x3f5, byte);
			return;
		}
		p->Read(0x80);
	}
}

int Floppy::Get()
{
	volatile int msr;
	int tmo;
	   
	for (tmo=0; tmo<128; tmo++)
	{
		msr = p->Read(0x3f4);
		if ((msr & 0xd0) == 0xd0)
			return p->Read(0x3f5);
		p->Read(0x80);
	}
	return -1;
}

bool Floppy::Seek(int track)
{
	Console* c = (Console*)Ob::Open("/Devices/Console");
	if (fdc_track == track)
		return true;
	MotorOn();
	   
	Send(0x0f);
	Send(0);
	Send(track);
	c->WriteLine("Seek:!Wait(true)");
	if (!Wait(true))
		return false;
	Process::Sleep(15);
	MotorOff();
	c->WriteLine("Seek:MotorOff");
	   
	if ((sr0 != 0x20) || (fdc_track != track))
		return false;
	else
		return true;
}

void Floppy::MotorOn()
{
	Console* c = (Console*)Ob::Open("/Devices/Console");
	if (!motor)
	{
		c->WriteLine("Turning motor on");
		mtick = -1;
		p->Write(0x3f2, 0x1c);
		Process::Sleep(500);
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
	Send(0x0f);
	Send(0);
	Send(1);
	Send(0x07);
	Send(0);
	MotorOff();
}

bool Floppy::Read(int block, char* buffer)
{
	return ReadWrite(block, buffer, true);
}

bool Floppy::Write(int block, char* buffer)
{
	return ReadWrite(block, buffer, false);
}

bool Floppy::ReadWrite(int block, char* buffer, bool read)
{
	int head, track, sector, tries, i;

	BlockToHTS(block, &head, &track, &sector);
	MotorOn();
	if (!read && buffer)
		Memory::Copy(buffer, dma, 512);
	   
	for (tries=0; tries<3; tries++)
	{
		if (p->Read(0x3f7) & 0x80)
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
	      
		p->Write(0x3f7, 0);
	      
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

	IoDisableInterrupts();
	p->Write(0x0a, channel | 4);
	p->Write(0x0c, 0);
	p->Write(0x0b, (read ? 0x48 : 0x44) + channel);
	p->Write(dmainfo[channel].page, page);
	p->Write(dmainfo[channel].offset, offset & 0xff);
	p->Write(dmainfo[channel].offset, offset >> 8);
	p->Write(dmainfo[channel].length, length & 0xff);
	p->Write(dmainfo[channel].length, length >> 8);
	p->Write(0x0a, channel);
	IoEnableInterrupts();
}
