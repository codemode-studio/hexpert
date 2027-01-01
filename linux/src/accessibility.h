#pragma once

#include <QList>
#include <QMutex>
#include <QThread>
#include <functional>
#include <memory>

struct _GMainContext;

namespace Accessibility {
bool connect();

// libatspi isn't thread-safe, so one thread makes every call and also reads what apps send between them.
class Thread {
public:
    Thread();
    ~Thread();
    void post(std::function<void()> job);

private:
    void work();
    _GMainContext *m_context;
    QMutex m_mutex;
    QList<std::function<void()>> m_jobs;
    bool m_stopping = false;
    std::unique_ptr<QThread> m_thread;
};
}
