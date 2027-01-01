#include <atspi/atspi.h>
#include "accessibility.h"

namespace Accessibility {

bool connect() {
    static QMutex mutex;
    const QMutexLocker lock(&mutex);
    if (!atspi_is_initialized() && atspi_init() != 0) {
        // libatspi counts a failed start as initialized, then aborts the program on the next call.
        atspi_exit();
        return false;
    }
    if (auto *context = g_main_context_get_thread_default())
        atspi_set_main_context(context);
    return true;
}

Thread::Thread() : m_context(g_main_context_new()), m_thread(QThread::create([this] { work(); })) {
    // libatspi reads its direct connections to apps on the main thread, whatever context it was given.
    qputenv("ATSPI_DISABLE_P2P", "1");
    m_thread->start();
}

Thread::~Thread() {
    {
        const QMutexLocker lock(&m_mutex);
        m_stopping = true;
    }
    g_main_context_wakeup(m_context);
    m_thread->wait();
    g_main_context_unref(m_context);
}

void Thread::post(std::function<void()> job) {
    {
        const QMutexLocker lock(&m_mutex);
        m_jobs.append(std::move(job));
    }
    g_main_context_wakeup(m_context);
}

void Thread::work() {
    g_main_context_push_thread_default(m_context);
    const auto next = [this](std::function<void()> &job) {
        const QMutexLocker lock(&m_mutex);
        if (!m_jobs.isEmpty())
            job = m_jobs.takeFirst();
        return job || !m_stopping;
    };
    for (std::function<void()> job; next(job); job = {}) {
        if (job)
            job();
        else
            g_main_context_iteration(m_context, TRUE);
    }
    g_main_context_pop_thread_default(m_context);
}

}
