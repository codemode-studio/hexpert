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

signals:
    void finished(const QJsonObject &result);

private:
    QTimer m_timer;
    QProcess *m_process = nullptr;
};
