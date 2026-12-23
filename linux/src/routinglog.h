#pragma once

#include "settings.h"
#include <QDateTime>
#include <QFile>

class RoutingLog : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool saved READ saved NOTIFY changed)
    Q_PROPERTY(QString problem READ problem NOTIFY changed)

public:
    explicit RoutingLog(Settings &settings);
    bool saved() const { return m_saved; }
    QString problem() const { return m_problem; }
    void begin(const QString &mode);
    void heard(const QByteArray &pcm);
    void record(QJsonObject request, const QJsonObject &decision, const QString &model, const QString &language);
    void outcome(const QString &result, const QString &detail);
    void clear();
    Q_INVOKABLE void erase();

signals:
    void changed();

private:
    void refresh(bool success);
    bool enabled() const;
    bool saveClip(const QString &file);
    static bool open(QFile &log, const QDateTime &now);

    const Settings &m_settings;
    QString m_mode;
    QString m_last;
    QByteArray m_audio;
    bool m_recordAudio = false;
    bool m_saved = false;
    QString m_problem;
};
