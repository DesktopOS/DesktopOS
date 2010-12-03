#include <termios.h>

extern "C" int tcsetattr(int fildes, int optional_actions, const struct termios *termios_p)
{
	return -1;
}
