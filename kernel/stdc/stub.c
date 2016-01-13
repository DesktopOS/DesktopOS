#include <wchar.h>

float              strtof  (const char* restrict nptr, char** restrict endptr)
{
    return 0.0;
}

double             strtod  (const char* restrict nptr, char** restrict endptr)
{
    return 0.0;
}

long double        strtold (const char* restrict nptr, char** restrict endptr)
{
    return 0.0;
}

float wcstof (__const wchar_t *__restrict __nptr,
             wchar_t **__restrict __endptr)
{
    return 0.0;
}

long double wcstold (__const wchar_t *__restrict __nptr,
                wchar_t **__restrict __endptr)
{
    return 0.0;
}

double wcstod (__const wchar_t *__restrict __nptr,
              wchar_t **__restrict __endptr)
{
    return 0.0;
}

int swprintf(wchar_t* restrict s, size_t n, const wchar_t* restrict format, ...)
{
    return 0;
}

long int sysconf (int __name)
{
    return -1;
}
