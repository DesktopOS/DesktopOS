#include <stddef.h>
#include "unwind-dw2-fde.h"

#define EH_FRAME_SECTION_NAME   ".eh_frame"

void *__dso_handle = 0;

static char __EH_FRAME_BEGIN__[]
     __attribute__((section(EH_FRAME_SECTION_NAME), aligned(4)))
     = { };

void frame_dummy()
{
    static struct object object;
    __register_frame_info(__EH_FRAME_BEGIN__, &object);
}