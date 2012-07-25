#include <kernel.h>
#include <pthread.h>

void* threadDataTable[512];
int freeEntry = 0;


int pthread_cond_broadcast(pthread_cond_t*)
{
    /// \todo Implement.
    return 0;
}

int pthread_cond_wait(pthread_cond_t*, pthread_mutex_t*)
{
    /// \todo Implement.
    return 0;
}

int pthread_key_create(pthread_key_t* key, void (*)(void*))
{
    /// \todo Better implementation.
    if (freeEntry >= 512)
    {
        Kernel::Panic("threadDataTable exhausted");
    }
 
    *key = freeEntry;
    freeEntry++;
    return 0;
}

void* pthread_getspecific(pthread_key_t key)
{
    return threadDataTable[key];
}

int pthread_mutex_lock(pthread_mutex_t* mutex)
{
    /// \todo Better implementation.
    *mutex = 1;
    return 0;
}

int pthread_mutex_unlock(pthread_mutex_t* mutex)
{
    /// \todo Better implementation.
    *mutex = 0;
    return 0;
}

int pthread_once(pthread_once_t* control, void (*init)(void))
{
    /// \todo Better implementation.
    if (control->init_executed == 0)
    {
        (*init)();
        control->init_executed = 1;
    }
    return 0;
}

int pthread_setspecific(pthread_key_t key, const void* data)
{
    /// \todo Better implementation.
    threadDataTable[key] = (void*)data;
    return 0;
}