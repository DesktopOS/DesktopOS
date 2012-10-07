#if defined(__x86_64__)
#define ACPI_MACHINE_WIDTH	64
#else
#define ACPI_MACHINE_WIDTH	32
#endif

#define ACPI_CACHE_T            ACPI_MEMORY_LIST
#define ACPI_USE_LOCAL_CACHE	1
#define ACPI_MUTEX_TYPE         ACPI_OSL_MUTEX

#define ACPI_DIV_64_BY_32(n_hi, n_lo, d32, q32, r32) \
{                           \
    q32 = n_hi / d32;       \
    r32 = n_lo / d32;       \
}

#define ACPI_SHIFT_RIGHT_64(n_hi, n_lo) \
{                           \
    n_hi >>= 1;    \
    n_lo >>= 1;    \
}