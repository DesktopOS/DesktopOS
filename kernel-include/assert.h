/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2008 Andrew Harper
* 
* Assertion
* Desktop Core Component
****************************************/

#ifndef ASSERT_H_1326655
#define ASSERT_H_1326655

#ifdef KDEBUG
#define assert(x)	((x) ? (void)0 : kpDebugPrintf(__FILE__, __LINE__, "%s", #x))

#else
#define assert(x)	((void)0)

#endif

#endif /*ASSERT_H_*/
