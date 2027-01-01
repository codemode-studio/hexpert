#pragma once

#include "accessibility.h"

#include <QFutureWatcher>
#include <QJsonObject>
#include <QList>
#include <atomic>
#include <functional>
#include <memory>

class TextTarget : public QObject {
    Q_OBJECT

public:
    ~TextTarget() override;
    void capture(const QJsonObject &window = {});
    void insert(const QString &text);
    void edit(const QString &remove, const QString &append);
    void cancel();

signals:
    void finished(bool inserted);
    void edited(bool ok);

private:
    struct Session;
    void start(std::function<bool()> job, std::shared_ptr<std::atomic<bool>> guard, void (TextTarget::*signal)(bool));

    Accessibility::Thread m_thread;
    std::shared_ptr<Session> m_session;
    std::shared_ptr<std::atomic<bool>> m_cancelled;
    QList<QFutureWatcher<bool> *> m_tasks;
};
