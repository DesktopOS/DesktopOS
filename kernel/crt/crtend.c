/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   CRT end (must be linked after other objects)
 *   Desktop Kernel Core Component
 **********************************************************/
#include <stdint.h>

static const uint32_t __FRAME_END__[] __attribute__((used, section(".eh_frame"), aligned(4))) = {};
