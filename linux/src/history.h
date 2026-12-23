#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QSet>
#include <QProcess>
#include <QVariantList>

class Settings;

class History : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList entries READ entries NOTIFY changed)
    Q_PROPERTY(QString problem READ problem NOTIFY problemChanged)
    Q_PROPERTY(QString playing READ playing NOTIFY playingChanged)

public:
    explicit History(Settings &settings);
    ~History() override;
    static QString day();
    Q_INVOKABLE QVariantList earlierWork() const;
    Q_INVOKABLE bool eraseRequest(const QString &day, const QString &request);
    Q_INVOKABLE bool eraseAllAssistant();
    Q_INVOKABLE bool openRecordingFolder(const QString &id);
    Q_INVOKABLE bool openRecordings();
    QString recordingFolder(const QString &id) const;
    static QString meetingDirectory(const QString &id);
    static QString transcriptPath(const QString &id);
    static QJsonObject manifest(const QString &id);
    static QJsonObject summary(const QString &id);
    static QList<QJsonObject> recordings();
    static QStringList transcriptLines(const QString &id, bool timestamps, const QString &query = {});
    static QString transcript(const QString &id);
    static QString speaker(const QString &source);
    bool append(const QString &id, QJsonObject event);
    void setRecording(const QString &id);
    void setAnswering(const QString &id, bool busy) {
        if (busy)
            m_answering.insert(id);
        else
            m_answering.remove(id);
        emit updated();
    }
    QVariantList entries() const { return m_entries; }
    QString problem() const { return m_problem; }
    QString playing() const { return m_playing; }
    Q_INVOKABLE void play(const QString &id, const QString &source);
    Q_INVOKABLE void stopPlayback();
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void clear();
    Q_INVOKABLE bool erase(const QString &id);

signals:
    void changed();
    void updated();
    void erased(const QString &id);
    void playingChanged();
    void problemChanged();

private:
    bool fail(const QString &message);
    bool openFolder(const QString &path);
    void clearProblem();
    const Settings &m_settings;
    QVariantList m_entries;
    QString m_problem;
    QString m_recording;
    QSet<QString> m_answering;
    QProcess m_player;
    QString m_playing;
};
