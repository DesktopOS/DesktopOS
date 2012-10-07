#include <cerrno>
#include <exceptions.h>
#include <kernel.h>
#include <process.h>
#include <pthread.h>
#include <sync.h>
using namespace Kernel;

void* threadDataTable[512];
int freeEntry = 0;


int pthread_cond_broadcast(pthread_cond_t* cond)
{
    reinterpret_cast<Event*>(*cond)->SetStatus(true);
    reinterpret_cast<Event*>(*cond)->SetStatus(false);
    return 0;
}

int pthread_cond_destroy(pthread_cond_t* cond)
{
    reinterpret_cast<Event*>(*cond)->Close();
    return 0;
}

int pthread_cond_init(pthread_cond_t* cond, const pthread_condattr_t* attr)
{
    if (*cond)
    {
        return EBUSY;
    }

    try
    {
        auto raii = Event::Create();
        raii->Reference();
        *cond = reinterpret_cast<void*>(raii.get());
    }
    catch (OutOfMemoryException& e)
    {
        return ENOMEM;
    }

    return 0;
}

int pthread_cond_signal(pthread_cond_t* cond)
{
    reinterpret_cast<Event*>(*cond)->Pulse();
    return 0;
}

int pthread_cond_timedwait(pthread_cond_t* cond,
                           pthread_mutex_t* mutex,
                           const struct timespec* abstime)
{
    throw NotImplementedException();
}

int pthread_cond_wait(pthread_cond_t* cond, pthread_mutex_t* mutex)
{
    reinterpret_cast<Mutex*>(*mutex)->Release();
    reinterpret_cast<Event*>(*cond)->Wait();
    reinterpret_cast<Mutex*>(*mutex)->Wait();
    return 0;
}

int pthread_detach(pthread_t thread)
{
    reinterpret_cast<Thread*>(thread)->Close();
    return 0;
}

int pthread_equal(pthread_t t1, pthread_t t2)
{
    return t1 == t2;
}

int pthread_join(pthread_t thread, void** value_ptr)
{
    reinterpret_cast<Thread*>(thread)->Wait();

    if (value_ptr)
    {
        *value_ptr = nullptr;
    }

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

int pthread_key_delete(pthread_key_t key)
{
    return 0;
}

void* pthread_getspecific(pthread_key_t key)
{
    return threadDataTable[key];
}

int pthread_mutex_destroy(pthread_mutex_t* mutex)
{
    if (*mutex != PTHREAD_MUTEX_INITIALIZER)
    {
        reinterpret_cast<Mutex*>(*mutex)->Close();
    }
    
    return 0;
}

int pthread_mutex_init(pthread_mutex_t* mutex, const pthread_mutexattr_t* attr)
{
    if (*mutex)
    {
        return EBUSY;
    }

    try
    {
        auto raii = Mutex::Create();
        raii->Reference();
        *mutex = reinterpret_cast<void*>(raii.get());
    }
    catch (OutOfMemoryException& e)
    {
        return ENOMEM;
    }

    return 0;
}

int pthread_mutex_lock(pthread_mutex_t* mutex)
{
    if (!*mutex)
    {
        auto raii = Mutex::Create();
        raii->Reference();
        *mutex = reinterpret_cast<void*>(raii.get());
    }

    reinterpret_cast<Mutex*>(*mutex)->Wait();
    return 0;
}

int pthread_mutex_trylock(pthread_mutex_t* mutex)
{
    if (!*mutex)
    {
        auto raii = Mutex::Create();
        raii->Reference();
        *mutex = reinterpret_cast<void*>(raii.get());
    }

    if (reinterpret_cast<Mutex*>(*mutex)->WaitTimeout(0))
    {
        return 0;
    }
    else
    {
        return EBUSY;
    }
}

int pthread_mutex_unlock(pthread_mutex_t* mutex)
{
    reinterpret_cast<Mutex*>(*mutex)->Release();
    return 0;
}

int pthread_mutexattr_destroy(pthread_mutexattr_t* attr)
{
    memset(attr, 0, sizeof(*attr));
    return 0;
}

int pthread_mutexattr_init(pthread_mutexattr_t* attr)
{
    memset(attr, 0, sizeof(*attr));
    attr->is_initialized = true;
    attr->recursive = true;
    attr->type = PTHREAD_MUTEX_DEFAULT;
    return 0;
}

int pthread_mutexattr_settype(pthread_mutexattr_t* attr, int type)
{
    attr->type = type;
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

pthread_t pthread_self()
{
    ProcessManager::CurrentThread->Reference();
    return reinterpret_cast<void*>(ProcessManager::CurrentThread);
}

int pthread_setspecific(pthread_key_t key, const void* data)
{
    /// \todo Better implementation.
    threadDataTable[key] = (void*)data;
    return 0;
}