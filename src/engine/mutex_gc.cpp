#if defined(GEKKO) || defined(GC_BUILD)

#include <engine/Mutex.h>
#include <gccore.h>

class GCMutex : public Mutex
{
public:
    GCMutex() : m_mutex(LWP_MUTEX_NULL), m_valid(false)
    {
        if (LWP_MutexInit(&m_mutex, false) == 0)
        {
            m_valid = true;
        }
    }

    ~GCMutex()
    {
        if (m_valid)
        {
            LWP_MutexDestroy(m_mutex);
            m_mutex = LWP_MUTEX_NULL;
            m_valid = false;
        }
    }

    void lock() 
    {
        if (m_valid)
        {
            LWP_MutexLock(m_mutex);
        }
    }

    void unlock() 
    {
        if (m_valid)
        {
            LWP_MutexUnlock(m_mutex);
        }
    }

private:
    mutex_t m_mutex;
    bool m_valid;
};

Mutex* createMutex()
{
    return new GCMutex();
}

#endif /* GEKKO || GC_BUILD */