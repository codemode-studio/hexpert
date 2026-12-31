#pragma once

#include <QJsonArray>
#include <QProcess>
#include <functional>

// What other apps do with sound: a call, where the microphone also hears people talking to each other, or music and videos.
class CallWatch : public QObject {
    Q_OBJECT

public:
    explicit CallWatch(QObject *parent = nullptr);
    ~CallWatch() override;
    bool active() const { return m_active; }
    void refresh();
    void check(std::function<void()> then);
    // The speakers another app plays through, or 0 when none does. A microphone can't hear Bluetooth headphones.
    int speakersPlaying() const { return m_speakers; }
    // What pw-dump listed last.
    const QJsonArray &objects() const { return m_objects; }
    static bool inCall(const QJsonArray &objects);
    static int speakersPlaying(const QJsonArray &objects);

signals:
    void changed();
    void refreshed();

private:
    void finish(const QJsonArray &objects);

    QProcess m_dump;
    QJsonArray m_objects;
    std::function<void()> m_then;
    bool m_active = false;
    int m_speakers = 0;
};
