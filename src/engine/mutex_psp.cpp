#if defined(PSP_BUILD) || defined(PSP)

#include <engine/Mutex.h>
#include <pspthreadman.h>

class PSPMutex : public Mutex
{
public:
    PSPMutex() : m_semaId(-1)
    {
        m_semaId = sceKernelCreateSema("gpp_mutex", 0, 1, 1, NULL);
    }

    ~PSPMutex()
    {
        if (m_semaId >= 0)
        {
            sceKernelDeleteSema(m_semaId);
            m_semaId = -1;
        }
    }

    void lock()
    {
        if (m_semaId >= 0)
        {
            sceKernelWaitSema(m_semaId, 1, NULL);
        }
    }

    void unlock()
    {
        if (m_semaId >= 0)
        {
            sceKernelSignalSema(m_semaId, 1);
        }
    }

private:
    SceUID m_semaId;
};

Mutex* createMutex()
{
    return new PSPMutex();
}

#endif /* PSP_BUILD || PSP */