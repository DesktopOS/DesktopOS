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
using namespace Kernel;

volatile bool ioDone;

void FloppyDone()
{
	ioDone = true;
}

Floppy::Floppy(char* name)
: Device(name)
{
	p = (Port*)Ob::Open("/Devices/Port");
	Reset();
}

void Floppy::Reset()
{
	p->Write(0x3f2,0);
	mtick = 0;
	motor = false;

	p->Write(0x3f4,0);
	p->Write(0x3f2,0x0c);
	ioDone = true;
	Wait(true);

	Send(0x03);
	Send(0xdf);
	Send(0x02);
	Seek(1);
	/*Recalibrate();
	dchange = false;*/
}

bool Floppy::Wait(bool sense)
{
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
	if (fdc_track == track)
		return true;
	MotorOn();
	   
	Send(0x0f);
	Send(0);
	Send(track);

	/*if (!Wait(true))
		return false;
	//Process::Sleep(15);
	MotorOff();
	   
	if ((sr0 != 0x20) || (fdc_track != track))
		return false;
	else*/
		return true;
}

void Floppy::MotorOn()
{
	if (!motor)
	{
		mtick = -1;
		p->Write(0x3f2, 0x1c);
		//Process::Sleep(500);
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
