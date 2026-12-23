#pragma once

#include "actionjob.h"
#include "monitor.h"
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <functional>

class Settings;

// Runs the monitor engine: what's due is read on this computer, one at a time, and only news reaches the assistant.
class Monitors : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList items READ items NOTIFY changed)

public:
    using Reply = std::function<void(QJsonObject)>;
    explicit Monitors(Settings &settings);
    QVariantList items() const;
    static QJsonObject definitions(bool windows);
    void run(const QString &tool, const QJsonObject &args, Reply reply);
    void cancelStart();
    bool has(const QString &id) const;
    void resume();
    void pause();
    void settle(const Monitoring::Monitor &monitor, const Monitoring::News &news, Monitoring::Outcome outcome);
    Q_INVOKABLE void stop(const QString &id);
    static QString report(const Monitoring::Monitor &monitor, const Monitoring::News &news);
    static QString planned(const Monitoring::Monitor &monitor, const Monitoring::News &news);

signals:
    void changed();
    void outdated(const QStringList &titles);
    void news(const Monitoring::Monitor &monitor, const Monitoring::News &news);

private:
    void check();
    void observed(const Monitoring::Observation &observation);
    void started(const Monitoring::Trigger &trigger, const QString &title, const QString &task, bool repeats, bool pauses = false);
    void save();
    Settings &m_settings;
    Monitoring::Engine m_engine;
    QStringList m_unsaved;
    std::optional<Monitoring::Monitor> m_current;
    ActionJob m_look;
    ActionJob m_first;
    Reply m_reply;
    QTimer m_timer;
    bool m_paused = true;
};
