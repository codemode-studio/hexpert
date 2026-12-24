#pragma once

#include <QJsonObject>
#include <QProcess>
#include <QTimer>

class ActionJob : public QObject {
    Q_OBJECT

public:
    explicit ActionJob(QObject *parent = nullptr);
    ~ActionJob() override;
    void start(const QString &name, const QJsonObject &args, const QJsonObject &window = {}, int timeoutMs = 45000);
    void cancel();
    static int worker();
    static bool claimPointer();
    static void releasePointer(bool byUser);

signals:
    void finished(const QJsonObject &result);
    void ownInput(bool active);
    void takenOver();

private:
    void read();
    QTimer m_timer;
    QProcess *m_process = nullptr;
    QByteArray m_reply;
};
