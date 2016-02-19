extern struct pthread g_pthread;

static inline struct pthread *__pthread_self()
{
	/*struct pthread *self;
	__asm__ __volatile__ ("mov %%fs:0,%0" : "=r" (self) );
	return self;*/
    return &g_pthread;
}

#define TP_ADJ(p) (p)

#define CANCEL_REG_IP 16
