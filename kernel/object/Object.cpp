/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Object class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/object.h>

namespace Desktop::Kernel
{

    ObjectRef Root;

    Object::Object(const std::string &path, InternalFlags flags, int signal)
        : m_flags(flags), m_refCount(0), m_signal(signal)
    {
        if (IsSet(flags, InternalFlags::WaitableNotify | InternalFlags::WaitableSync) ||
            (signal < 0))
        {
            throw InvalidParameterException();
        }

        //
        // Prevent the object from being opened until construction is complete.
        //
        m_flags |= InternalFlags::DeletionInProgress;

        if (!path.empty())
        {
            if (path[0] != '/')
            {
                throw InvalidParameterException();
            }

            m_name = path.substr(path.find_last_of('/') + 1);
            m_parent = InternalOpen(path.substr(0, path.find_last_of('/')));
            m_parent->AddChild(this);
        }
    }

    Object::~Object()
    {
    }

    void Object::AddChild(Object *object)
    {
        if (!IsDirectory())
        {
            throw NotADirectoryException();
        }

        Lock::Region lock(m_lock);

        if (m_children.count(object->m_name))
        {
            throw AlreadyExistsException();
        }

        m_children[object->m_name] = object;
    }

    void Object::Close()
    {
        int newRefCount = --m_refCount;
        if (!newRefCount &&
            ((m_flags & InternalFlags::DeletionInProgress) || !(m_flags & InternalFlags::Persistent)))
        {
            if (!m_name.empty())
            {
                m_parent->RemoveChild(this);
            }

            delete this;
        }
        else if (newRefCount < 0)
        {
            Panic("Object closed when there are no outstanding references");
        }
    }

    ObjectRef Object::Create(const std::string &path, CreateFlags flags)
    {
        if (IsSet(flags, CreateFlags::CreateOnly | CreateFlags::OpenOnly))
        {
            throw InvalidParameterException();
        }

        InternalFlags internal = InternalFlags::None;
        if (IsSet(flags, CreateFlags::Directory))
        {
            internal |= InternalFlags::Directory;
        }
        if (IsSet(flags, CreateFlags::Persistent))
        {
            internal |= InternalFlags::Persistent;
        }

        if (path.empty())
        {
            if (IsSet(flags, CreateFlags::OpenOnly))
            {
                throw InvalidParameterException();
            }

            goto Construct;
        }

        if (IsSet(flags, CreateFlags::CreateOnly))
        {
            goto Construct;
        }
        else if (IsSet(flags, CreateFlags::OpenOnly))
        {
            return Open(path);
        }
        else
        {
            try
            {
                return Open(path);
            }
            catch (NotFoundException)
            {
                goto Construct;
            }
        }

    Construct:
        auto object = new Object(path, internal);
        object->InitializationComplete();
        return object->MakeShared();
    }

    void Object::Delete()
    {
        m_flags |= InternalFlags::DeletionInProgress;
    }

    size_t Object::GetAttribute(const std::string &name, void *buffer, size_t length)
    {
        throw NotFoundException();
    }

    std::vector<std::string> Object::GetAttributeList()
    {
        std::vector<std::string> list;
        return GetAttributeList(list);
    }

    std::vector<std::string> &Object::GetAttributeList(std::vector<std::string> &list)
    {
        return list;
    }

    const std::string &Object::GetName() const
    {
        return m_name;
    }

    std::string Object::GetPath() const
    {
        std::string path = "/" + m_name;

        for (auto parent = m_parent; parent && parent->m_parent; parent = parent->m_parent)
        {
            path = "/" + parent->m_name + path;
        }

        return path;
    }

    uint64_t Object::GetSize() const
    {
        return 0;
    }

    void Object::InitializationComplete()
    {
        m_flags ^= InternalFlags::DeletionInProgress;
    }

    ObjectRef Object::InternalOpen(const std::string &path)
    {
        if (path.empty())
        {
            return Root;
        }

        Object *object = Root.get();
        size_t position = 1;
        for (;;)
        {
            size_t nextPosition = path.find('/', position);
            if (nextPosition == std::string::npos)
            {
                break;
            }
            else if ((nextPosition - position) == 0)
            {
                throw InvalidParameterException();
            }

            std::string component = path.substr(position, nextPosition - position);

            Lock::Region lock(object->m_lock, Lock::Access::Shared);
            if (!object->m_children.count(component))
            {
                throw NotFoundException();
            }

            object = object->m_children[component];
            position = nextPosition + 1;
        }

        std::string name = path.substr(position);
        if (name.empty())
        {
            throw InvalidParameterException();
        }

        Lock::Region lock(object->m_lock, Lock::Access::Shared);
        if (!object->m_children.count(name))
        {
            throw NotFoundException();
        }

        //
        // If the object is being deleted (or constructed), act as if it does not exist.
        //
        object = object->m_children[name];
        if (object->m_flags & InternalFlags::DeletionInProgress)
        {
            throw NotFoundException();
        }

        return object->MakeShared();
    }

    void intrusive_ptr_add_ref(Object *object)
    {
        object->Reference();
    }

    void intrusive_ptr_release(Object *object)
    {
        object->Close();
    }

    bool Object::IsDirectory() const
    {
        return (m_flags & InternalFlags::Directory);
    }

    ObjectRef Object::Open(const std::string &path)
    {
        if (path[0] != '/')
        {
            throw InvalidParameterException();
        }

        return InternalOpen(path);
    }

    std::pair<Object::AttributeNamespace, std::string> Object::ParseAttributeName(
        const std::string &name)
    {
        std::pair<AttributeNamespace, std::string> ret;

        if (name.substr(0, 7) == "Device.")
        {
            ret.first = AttributeNamespace::Device;
        }
        else if (name.substr(0, 7) == "System.")
        {
            ret.first = AttributeNamespace::System;
        }
        else if (name.substr(0, 5) == "User.")
        {
            ret.first = AttributeNamespace::User;
        }
        else
        {
            throw InvalidParameterException();
        }

        auto separator = name.find_first_of('.');
        if ((separator == std::string::npos) || (separator != name.find_last_of('.')))
        {
            throw InvalidParameterException();
        }

        ret.second = name.substr(separator + 1);
        if (ret.second.empty())
        {
            throw InvalidParameterException();
        }

        return ret;
    }

    uint64_t Object::Read(void *buffer, uint64_t length, uint64_t start)
    {
        throw NotImplementedException();
    }

    void Object::Reference()
    {
        ++m_refCount;
    }

    void Object::RemoveChild(Object *object)
    {
        Lock::Region lock(m_lock);
        m_children.erase(object->m_name);
    }

    void Object::SetAttribute(const std::string &name,
                              const void *buffer,
                              size_t length,
                              AttributeFlags flags)
    {
        throw NotImplementedException();
    }

    int Object::Signal(int count, int maxCount)
    {
        if ((m_flags & (InternalFlags::WaitableNotify | InternalFlags::WaitableSync)) == 0)
        {
            throw InvalidOperationException();
        }

        Lock::Region lock(m_lock);
        int oldCount = m_signal;

        //
        // WaitableNotify objects wake all waiters (and further attempts to wait succeed without
        // blocking). A signal of 1 represents a signalled object, and 0 represents non-signalled.
        //
        if (m_flags & InternalFlags::WaitableNotify)
        {
            if (count != 1)
            {
                throw InvalidParameterException();
            }

            m_signal = 1;
            Wake(INT_MAX);
        }
        else
        {
            //
            // WaitableSync objects wake up to as many waiters as specified by count. The signal is
            // incremented by count as well.
            //
            if ((count < 1) || ((m_signal + count) > maxCount))
            {
                throw InvalidParameterException();
            }

            m_signal += count;

            //
            // Check for overflow.
            //
            if (m_signal <= 0)
            {
                assert(false);
                m_signal = INT_MAX;
            }

            //
            // Any count above zero must be discarded, since only threads which caused the count to
            // decrement below zero were blocked.
            //
            Wake(count - std::max(m_signal, 0));
        }

        return oldCount;
    }

    void Object::Unsignal()
    {
        if ((m_flags & InternalFlags::WaitableNotify) == 0)
        {
            throw InvalidOperationException();
        }

        Lock::Region lock(m_lock);
        m_signal = 0;
    }

    bool Object::Wait(int64_t timeout)
    {
        ObjectRef objects[1];
        objects[0] = MakeShared();

        if (WaitMultiple(1, objects, timeout) == 0)
        {
            //
            // The specified object was signalled.
            //
            return true;
        }

        //
        // The timeout was reached.
        //
        return false;
    }

    int Object::WaitMultiple(int number, ObjectRef objects[], int64_t timeout)
    {
        for (int i = 0; i < number; ++i)
        {
            if ((objects[i]->m_flags & (InternalFlags::WaitableNotify | InternalFlags::WaitableSync)) == 0)
            {
                throw InvalidOperationException();
            }
        }

        auto thread = CurrentPcb()->CurrentThread;
        assert(thread->m_state == Thread::State::Running);

        //
        // Place the thread into the first wait state: WaitProcessing. In this state, the wait can be
        // aborted by finding a signalled object. It can also be aborted if an object for which a wait
        // block has already been constructed is signalled. A thread in WaitProcessing may be preempted
        // and placed on the ready queue, but its state will not change to Ready.
        //
        thread->m_state = Thread::State::WaitProcessing;

        int earlyAbort = -1;
        for (int i = 0; i < number; ++i)
        {
            //
            // If the wait has been aborted (due to an object that the thread is attempting to wait on
            // being signalled), do not process further objects. There is no particular synchronization
            // requirement here -- aborting early is an optimization.
            //
            if (thread->m_state == Thread::State::WaitAborted)
            {
                break;
            }

            //
            // All operations on object signal and waiter lists requires the object lock to be held.
            // The thread does not require a lock, as the thread itself (while running) is the only
            // actor to modify its awaiting list.
            //
            Lock::Region lock(objects[i]->m_lock);

            if (((objects[i]->m_flags & InternalFlags::WaitableNotify) && (objects[i]->m_signal)) ||
                ((objects[i]->m_flags & InternalFlags::WaitableSync) && (--objects[i]->m_signal >= 0)))
            {
                //
                // The object is signalled (with decremented signal count if needed), so the wait is
                // satisfied.
                //
                earlyAbort = i;
                thread->m_state = Thread::State::WaitAborted;
            }
            else
            {
                //
                // Construct a wait block and insert it in the object's waiters list and the thread's
                // awaiting list.
                //
                auto block = std::make_shared<WaitBlock>(objects[i], thread, i);
                objects[i]->m_waiters.insert(block);
                thread->m_awaiting.push_back(block);
            }
        }

        //
        // If a timeout of 0 is specified and the wait has not been aborted, no signalled objects were
        // found. Clear all wait blocks and return -1, representing a timeout.
        //
        if ((timeout == 0) && (thread->m_state != Thread::State::WaitAborted))
        {
            thread->ProcessWaitBlocks(true);
            return -1;
        }

        //
        // If a non-infinite, non-zero timeout is specified and no signalled object has been found, set
        // up a wait block and then set the thread's timer to the requested timeout value. The order is
        // important to ensure that the wait will be satisfied even if the timer expires immediately.
        //
        if ((timeout > 0) && (timeout != -1) && (thread->m_state != Thread::State::WaitAborted))
        {
            auto timer = thread->m_timer;

            {
                Lock::Region lock(timer->m_lock);
                auto block = std::make_shared<WaitBlock>(timer, thread, -1);
                timer->m_waiters.insert(block);
                thread->m_awaiting.push_back(block);
            }

            timer->Set(Timer::Type::Relative, timeout);
        }

        //
        // It is now time to commit to the wait. Once the wait is committed, the scheduler must
        // deschedule the thread, and the wait cannot abort. Additionally, this must occur at dispatch
        // level because any signalling objects will spin waiting for the state to change from
        // WaitCommitted to Waiting (which the scheduler sets after the thread is descheduled).
        //
        {
            InterruptProtection::Region ipr(Irql::Dispatch);

            std::underlying_type<Thread::State>::type expected = Thread::State::WaitProcessing;
            if (!thread->m_state.compare_exchange_strong(expected, Thread::State::WaitCommitted))
            {
                ipr.Lower();

                //
                // If the thread was not in WaitProcessing, the wait must have been aborted.
                //
                assert(expected == Thread::State::WaitAborted);

                //
                // Since the wait has aborted, clear all wait blocks. If the abort happened in the
                // earlier processing loop, there will not be a wait block for that object, so the
                // object index stored at that time must be returned to the caller.
                //
                int ret = thread->ProcessWaitBlocks(true);
                if (earlyAbort != -1)
                {
                    ret = earlyAbort;
                }

                return ret;
            }

            //
            // Deschedule the thread and transition to Waiting.
            //
            InvokeScheduler(-1);
        }

        //
        // At this point, the thread has exited the Waiting state and is now running again. Clear the
        // wait blocks.
        //
        return thread->ProcessWaitBlocks(false);
    }

    //
    // Object lock must already be held when calling this function!
    //
    void Object::Wake(int count)
    {
        assert(count >= 0);

        while (count && m_waiters.size())
        {
            --count;

            //
            // Find a waiter to wake.
            //
            auto itr = m_waiters.begin();
            auto block = *itr;
            auto thread = block->Thread;

            //
            // Remove wait block from waiters list and mark it as signalled.
            //
            m_waiters.erase(itr);
            block->Signalled = true;

        retry:
            std::underlying_type<Thread::State>::type expected = Thread::State::WaitProcessing;
            if (thread->m_state.compare_exchange_strong(expected, Thread::State::WaitAborted) ||
                (expected == Thread::State::WaitAborted) ||
                (expected == Thread::State::Ready))
            {
                //
                // If the thread is still processing the wait, abort its wait so that it can complete
                // early. If the thread is already aborted or ready (meaning someone else got to it
                // first), continue processing the waiters list.
                //
                continue;
            }
            else if (expected == Thread::State::WaitCommitted)
            {
                //
                // If the wait is committed but the thread is still running, spin until the state
                // changes.
                //
                _mm_pause();
                goto retry;
            }

            expected = Thread::State::Waiting;
            if (thread->m_state.compare_exchange_strong(expected, Thread::State::Ready))
            {
                //
                // Attempt to transition the thread from the Waiting state to Ready. If this is
                // successful, place the thread on the ready queue.
                //
                thread->AddToRunQueue();
            }
            else
            {
                //
                // Someone else got to it first.
                //
                assert(expected == Thread::State::Ready);
            }
        }
    }

    uint64_t Object::Write(const void *buffer, uint64_t length, uint64_t start)
    {
        throw NotImplementedException();
    }

    WaitBlock::WaitBlock(ObjectRef object, class Thread *thread, int number)
        : Object(object), Thread(thread), Number(number), Signalled(false)
    {
    }
}
