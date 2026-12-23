#pragma once

#include <QFutureWatcher>
#include <QList>
#include <QJsonObject>
#include <QThreadPool>
#include <atomic>
#include <memory>

class TextTarget : public QObject {
    Q_OBJECT

public:
    TextTarget();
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
    void track(QFuture<bool> future, std::shared_ptr<std::atomic<bool>> guard, void (TextTarget::*signal)(bool));

    QThreadPool m_pool;
    QFuture<void> m_capture;
    std::shared_ptr<Session> m_session;
    std::shared_ptr<std::atomic<bool>> m_cancelled;
    QList<QFutureWatcher<bool> *> m_tasks;
};
