#pragma once

#include "meeting.h"
#include "settings.h"

#include <QDateTime>
#include <QFileSystemWatcher>
#include <QHash>
#include <QTimeZone>
#include <QTimer>
#include <QUrl>
#include <memory>
#include <optional>

struct UpcomingMeeting {
    struct Id {
        qint64 startMs = 0;
        QString host;
        QString path;

        bool operator==(const Id &other) const {
            return startMs == other.startMs && host == other.host && path == other.path;
        }
        bool operator!=(const Id &other) const { return !(*this == other); }
    };

    Id id;
    QString title;
    QDateTime start;
    QDateTime end;
    QUrl url;
    QString provider;

    bool isDue(const QDateTime &now) const;

    bool operator==(const UpcomingMeeting &other) const {
        return id == other.id && title == other.title && start == other.start
            && end == other.end && url == other.url && provider == other.provider;
    }
    bool operator!=(const UpcomingMeeting &other) const { return !(*this == other); }
};

inline size_t qHash(const UpcomingMeeting::Id &id, size_t seed = 0) noexcept {
    return qHashMulti(seed, id.startMs, id.host, id.path);
}

class MeetingReminders {
public:
    std::optional<UpcomingMeeting> next(const QList<UpcomingMeeting> &meetings, const QDateTime &now);
    void dismiss(const UpcomingMeeting &meeting);
    void clear();
    qsizetype dismissedCount() const { return m_dismissed.size(); }

private:
    QHash<UpcomingMeeting::Id, QDateTime> m_dismissed;
};

class Calendar : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(QString title READ title NOTIFY changed)
    Q_PROPERTY(QString provider READ provider NOTIFY changed)
    Q_PROPERTY(QString startTime READ startTime NOTIFY changed)
    Q_PROPERTY(QUrl url READ url NOTIFY changed)
    Q_PROPERTY(QString problem READ problem NOTIFY changed)
    Q_PROPERTY(QString path READ path NOTIFY changed)

public:
    Calendar(Settings &settings, Meeting &meeting, QObject *parent = nullptr);
    ~Calendar() override;

    bool active() const { return m_current.has_value(); }
    QString title() const { return m_current ? m_current->title : QString{}; }
    QString provider() const { return m_current ? m_current->provider : QString{}; }
    QString startTime() const;
    QUrl url() const { return m_current ? m_current->url : QUrl{}; }
    QString problem() const { return !m_joinProblem.isEmpty() ? m_joinProblem : m_scanProblem; }
    QString path() const { return m_path; }

    Q_INVOKABLE bool join(bool record = false);
    Q_INVOKABLE void dismiss();
    Q_INVOKABLE bool validPath(const QString &path) const;

    static QString providerForUrl(const QUrl &url);
    static std::optional<UpcomingMeeting> extractMeeting(const QString &title, const QDateTime &start,
                                                         const QDateTime &end, const QStringList &fields);
    static QList<UpcomingMeeting> parseIcs(const QByteArray &data, const QDateTime &now,
                                           const QTimeZone &localZone = QTimeZone::systemTimeZone());
    static QString expandPath(const QString &path);
    static bool isValidPath(const QString &path);
    static QStringList calendarFiles(const QString &path, QString *problem = nullptr);

signals:
    void changed();
    void reminderReady();
    void recordingFailed();

private:
    struct Cache;

    bool enabled() const;
    void refresh();
    void evaluate();
    void syncConfig();
    void stopWatching();
    void watchPath();
    void scanFiles(bool force);
    void setScanProblem(const QString &message);
    void setJoinProblem(const QString &message);
    void clearCurrent();

    Settings &m_settings;
    Meeting &m_meeting;
    QFileSystemWatcher m_watcher;
    QTimer m_reloadTimer;
    QTimer m_rescanTimer;
    QTimer m_tickTimer;
    QString m_path;
    QString m_scanProblem;
    QString m_joinProblem;
    MeetingReminders m_reminders;
    std::optional<UpcomingMeeting> m_current;
    std::unique_ptr<Cache> m_cache;
};
