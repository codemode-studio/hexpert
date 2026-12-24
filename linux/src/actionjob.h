#pragma once

#include <QFile>
#include <QJsonObject>
#include <QProcess>
#include <QTimer>
#include <memory>

// Marks input Hexpert sends itself, so it is not mistaken for the user taking over.
struct OwnInput {
    OwnInput();
    ~OwnInput();
    bool allowed = false;
};

class ActionJob : public QObject {
    Q_OBJECT

public:
    explicit ActionJob(QObject *parent = nullptr);
    ~ActionJob() override;
    void start(const QString &name, const QJsonObject &args, const QJsonObject &window = {}, int timeoutMs = 45000);
    void cancel();
    static int worker(int result);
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
    QByteArray m_notices;
    // In memory only. It can hold a picture, which would crawl through a pipe while the app is drawing.
    std::unique_ptr<QFile> m_result;
};
