#pragma once

#include "assistant.h"
#include "questiondetector.h"
#include "transcriber.h"
#include "meetingarchive.h"
#include "speechsegments.h"
#include "hexfollower.h"

class Meeting : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool recording READ recording NOTIFY changed)
    Q_PROPERTY(bool finishing READ finishing NOTIFY changed)
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(bool following READ following NOTIFY changed)
    Q_PROPERTY(QString followProblem READ followProblem NOTIFY changed)
    Q_PROPERTY(bool sharing READ sharing NOTIFY changed)
    Q_PROPERTY(QString title READ title NOTIFY changed)
    Q_PROPERTY(QString problem READ problem NOTIFY changed)
    Q_PROPERTY(QString transcript READ transcript NOTIFY transcriptChanged)
    Q_PROPERTY(QString duration READ duration NOTIFY tick)
    Q_PROPERTY(Assistant *assistant READ assistant CONSTANT)

public:
    Meeting(Settings &settings, History &history);
    ~Meeting() override;
    bool recording() const { return m_active && !m_finishing; }
    bool finishing() const { return m_finishing; }
    bool active() const { return m_active || m_following; }
    bool following() const { return m_following; }
    QString followProblem() const { return m_followProblem; }
    bool sharing() const { return m_sharing; }
    QString id() const { return m_id; }
    QString title() const { return m_title; }
    QString problem() const { return m_problem; }
    QString transcript() const { return m_transcript; }
    QString duration() const;
    Assistant *assistant() { return &m_agent; }
    Q_INVOKABLE bool start(const QString &title);
    Q_INVOKABLE void stop();
    Q_INVOKABLE void skipTranscription();
    Q_INVOKABLE bool open(const QString &id);
    Q_INVOKABLE void allowSharing(bool enabled);
    Q_INVOKABLE bool ask(const QString &kind, const QString &text = {});
    Q_INVOKABLE void close();

signals:
    void changed();
    void tick();
    void transcriptChanged();
    void capturing();
    void ended();

private:
    struct Track {
        QString source;
        QProcess *process = nullptr;
        qint64 received = 0;
        qint64 lastRead = 0;
        SpeechSegments speech;
        QString previous;
        qint64 previousEnd = 0;
    };
    void begin(Track &track);
    void read(Track &track, bool final);
    void done(Track &track);
    void next();
    void transcribed(const QString &text, bool success);
    void suggest(const QString &text, qint64 seconds);
    void finish();
    void stopJobs();
    void warn(const QString &message);
    void updateFollowing();
    void follow(const QJsonObject &entry, const QString &text, const QString &latest, qint64 seconds);

    Settings &m_settings;
    History &m_history;
    Assistant m_agent;
    MeetingArchive m_archive;
    Track m_mic;
    Track m_system;
    Transcriber m_transcriber;
    HexFollower m_follower;
    QString m_followProblem;
    bool m_following = false;
    QList<Utterance> m_queue;
    Utterance m_current;
    QTimer m_clock;
    QElapsedTimer m_elapsed;
    QString m_model;
    QString m_language;
    QString m_id;
    QString m_title;
    QString m_problem;
    QString m_transcript;
    QMultiMap<qint64, QString> m_lines;
    QuestionDetector m_questions;
    bool m_active = false;
    bool m_finishing = false;
    bool m_sharing = false;
    bool m_skipped = false;
};
