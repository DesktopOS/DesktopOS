#include <stdio.h>
#include <string.h>

void* memchr(const void* ptr, int value, size_t num)
{
    //return __builtin_memchr(ptr, value, num);
}

int memcmp(const void* ptr1, const void* ptr2, size_t num)
{
    //return __builtin_memcmp(ptr1, ptr2, num);
}

int snprintf(char* str, size_t size, const char* format, ...)
{
}

int strncmp(const char* str1, const char* str2, size_t num)
{
    //return __builtin_strncmp(str1, str2, num);
}