/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   CRT initialization
 *   Desktop Kernel Core Component
 **********************************************************/

typedef void (*func_ptr)();

extern func_ptr __init_array_start __attribute__((weak));
extern func_ptr __init_array_end __attribute__((weak));

static void __do_global_ctors_aux()
{
    for (func_ptr *p = &__init_array_start; p != &__init_array_end; ++p)
    {
        (*p)();
    }
}

void __attribute__((used)) __attribute__((section(".init"))) _init()
{
    __do_global_ctors_aux();
}
