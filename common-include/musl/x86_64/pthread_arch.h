extern struct pthread g_pthread;

static inline struct pthread *__pthread_self()
{
    return &g_pthread;
}

#define TP_ADJ(p) (p)

#define MC_PC gregs[REG_RIP]
