#include <cerrno>
#include <exceptions.h>
#include <kernel.h>
#include <process.h>
#include <pthread.h>
#include <sync.h>
using namespace Kernel;

void* threadDataTable[512];
int freeEntry = 0;


int pthread_cond_broadcast(pthread_cond_t* cond) throw()
{
    if (!*cond)
    {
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
    }

    reinterpret_cast<Event*>(*cond)->SetStatus(true);
    reinterpret_cast<Event*>(*cond)->SetStatus(false);
    return 0;
}

int pthread_cond_destroy(pthread_cond_t* cond) throw()
{
    if (*cond)
    {
        reinterpret_cast<Event*>(*cond)->Close();
    }

    return 0;
}

int pthread_cond_init(pthread_cond_t* cond, const pthread_condattr_t* attr) throw()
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

int pthread_cond_signal(pthread_cond_t* cond) throw()
{
    if (!*cond)
    {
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
    }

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
    if (!*cond)
    {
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
    }

    reinterpret_cast<Mutex*>(*mutex)->Release();
    reinterpret_cast<Event*>(*cond)->Wait();
    reinterpret_cast<Mutex*>(*mutex)->Wait();
    return 0;
}

int pthread_detach(pthread_t thread) throw()
{
    reinterpret_cast<Thread*>(thread)->Close();
    return 0;
}

int pthread_equal(pthread_t t1, pthread_t t2) throw()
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

int pthread_key_create(pthread_key_t* key, void (*)(void*)) throw()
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

int pthread_key_delete(pthread_key_t key) throw()
{
    return 0;
}

void* pthread_getspecific(pthread_key_t key) throw()
{
    return threadDataTable[key];
}

int pthread_mutex_destroy(pthread_mutex_t* mutex) throw()
{
    if (*mutex)
    {
        reinterpret_cast<Mutex*>(*mutex)->Close();
    }
    
    return 0;
}

int pthread_mutex_init(pthread_mutex_t* mutex, const pthread_mutexattr_t* attr) throw()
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

int pthread_mutex_lock(pthread_mutex_t* mutex) throw()
{
    if (!*mutex)
    {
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
    }

    reinterpret_cast<Mutex*>(*mutex)->Wait();
    return 0;
}

int pthread_mutex_trylock(pthread_mutex_t* mutex) throw()
{
    if (!*mutex)
    {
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

int pthread_mutex_unlock(pthread_mutex_t* mutex) throw()
{
    reinterpret_cast<Mutex*>(*mutex)->Release();
    return 0;
}

int pthread_mutexattr_destroy(pthread_mutexattr_t* attr) throw()
{
    memset(attr, 0, sizeof(*attr));
    return 0;
}

int pthread_mutexattr_init(pthread_mutexattr_t* attr) throw()
{
    memset(attr, 0, sizeof(*attr));
    return 0;
}

int pthread_mutexattr_settype(pthread_mutexattr_t* attr, int type) throw()
{
    return 0;
}

int pthread_once(pthread_once_t* control, void (*init)(void))
{
    /// \todo Better implementation.
    if (*control == 0)
    {
        (*init)();
        *control = 1;
    }
    return 0;
}

int pthread_rwlock_rdlock(pthread_rwlock_t *rwlock) throw()
{
    auto token = reinterpret_cast<Lock::ReaderWriter*>(rwlock);

    try
    {
        Lock::AcquireExclusive(*token);
        return 0;
    }
    catch (InvalidOperationException)
    {
        return -EDEADLK;
    }
    catch (...)
    {
        return -EINVAL;
    }
}

int pthread_rwlock_unlock(pthread_rwlock_t *rwlock) throw()
{
    auto token = reinterpret_cast<Lock::ReaderWriter*>(rwlock);

    try
    {
        Lock::Release(*token);
        return 0;
    }
    catch (InvalidOperationException)
    {
        return -EPERM;
    }
    catch (...)
    {
        return -EINVAL;
    }
}

int pthread_rwlock_wrlock(pthread_rwlock_t *rwlock) throw()
{
    auto token = reinterpret_cast<Lock::ReaderWriter*>(rwlock);

    try
    {
        Lock::AcquireExclusive(*token);
        return 0;
    }
    catch (InvalidOperationException)
    {
        return -EDEADLK;
    }
    catch (...)
    {
        return -EINVAL;
    }
}

pthread_t pthread_self() throw()
{
    ProcessManager::CurrentThread->Reference();
    return reinterpret_cast<void*>(ProcessManager::CurrentThread);
}

int pthread_setspecific(pthread_key_t key, const void* data) throw()
{
    /// \todo Better implementation.
    threadDataTable[key] = (void*)data;
    return 0;
}