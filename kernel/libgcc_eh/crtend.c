#include <stddef.h>
#include "unwind-dw2-fde.h"

#define EH_FRAME_SECTION_NAME   ".eh_frame"

# if __INT_MAX__ == 2147483647
typedef int int32;
# elif __LONG_MAX__ == 2147483647
typedef long int32;
# elif __SHRT_MAX__ == 2147483647
typedef short int32;
# else
#  error "Missing a 4 byte integer"
# endif
static int32 __FRAME_END__[]
    __attribute__ ((used, section(EH_FRAME_SECTION_NAME), aligned(sizeof(int32))))
    = { 0 };