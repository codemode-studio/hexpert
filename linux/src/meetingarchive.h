#pragma once

#include <QFile>
#include <QJsonObject>

class MeetingArchive {
public:
    ~MeetingArchive();
    bool create(const QString &title);
    QString id() const { return m_manifest["id"].toString(); }
    QString title() const { return m_manifest["title"].toString(); }
    qint64 startTime() const { return m_manifest["startedAt"].toInteger(); }
    bool audio(const QString &source, const QByteArray &bytes);
    bool line(const QJsonObject &record);
    bool finish(const QString &issue);
    static bool recover();

private:
    QJsonObject m_manifest;
    QFile m_transcript;
    QFile m_microphone;
    QFile m_system;
};
