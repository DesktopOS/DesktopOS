#include <termios.h>

extern "C" int tcgetattr(int fildes, struct termios *termios_p)
{
	return -1;
}
