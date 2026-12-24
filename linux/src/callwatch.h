#pragma once

#include <QJsonArray>
#include <QProcess>
#include <functional>

// Whether another app is in a call, so the microphone also hears people talking to each other.
class CallWatch : public QObject {
    Q_OBJECT

public:
    explicit CallWatch(QObject *parent = nullptr);
    ~CallWatch() override;
    bool active() const { return m_active; }
    void refresh();
    void check(std::function<void()> then);
    static bool inCall(const QJsonArray &objects);

signals:
    void changed();

private:
    void finish(bool active);

    QProcess m_dump;
    std::function<void()> m_then;
    bool m_active = false;
};
