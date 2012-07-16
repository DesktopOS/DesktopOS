#include <kernel.h>
#include <stdlib.h>

extern "C"
void abort()
{
	Kernel::Panic("Execution has been aborted");
	while (true);
}

extern "C"
void __assert_func(
    const char* file,
    int line,
    const char* func,
    const char* failedexpr)
{
  abort();
}

/*long double strtold(char *s, char **se)
{
  union uconv x;
  LDPARMS rnd;
  LDPARMS *ldp = &rnd;
  int lenldstr;

  rnd.rlast = -1;
  rnd.rndprc = NBITS;

  lenldstr = asctoeg( s, &x.pe, LDBL_MANT_DIG, ldp );
  if (se)
    *se = s + lenldstr;
  return x.d;
}*/