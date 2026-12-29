#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimeZone>
#include <optional>

namespace Monitoring {

struct Sign {
    enum class Kind { Disappears, Appears };

    Kind kind = Kind::Disappears;
    QString text;

    static Sign disappears(QString text);
    static Sign appears(QString text);
    bool operator==(const Sign &other) const;
    bool operator!=(const Sign &other) const { return !(*this == other); }
};

struct Row {
    int depth = 0;
    QString role;
    QString text;

    bool operator==(const Row &other) const;
    bool operator!=(const Row &other) const { return !(*this == other); }
};

struct WindowContent {
    QList<Row> rows;
    bool complete = true;
    bool loading = false;

    bool isLoading() const;
    std::optional<QStringList> places(const Sign &sign, const QString &item = {}) const;
};

struct Window {
    QJsonObject target;
    QString windowId;
    QString app;
    QString title;
    bool terminal = false;

    bool sameWindow(const Window &other) const;
    bool sameView(const Window &other) const;
    QString shortTitle() const;
    QString displayName() const;
    Window retitled(const QString &newTitle) const;
    bool operator==(const Window &other) const;
    bool operator!=(const Window &other) const { return !(*this == other); }
};

struct WatchPlan {
    QString windowId;
    QString item;
    Sign sign;
    int minutes = 1;
    // Text shown for as long as the work goes on. With it, the sign is a prompt the task answers each time, until the work ends.
    QString during = {};

    bool operator==(const WatchPlan &other) const;
    bool operator!=(const WatchPlan &other) const { return !(*this == other); }
};

enum class Check {
    Waiting,
    Happened,
    Ended,
    OutOfView,
};

struct WindowWatch {
    WatchPlan plan;
    Window window;

    static std::optional<WindowWatch> create(const WatchPlan &plan, const Window &window,
                                             const WindowContent &content, QString *error = nullptr);
    Check check(const WindowContent &content, const Window &current) const;
    // The end of the work, as a watch of its own.
    WindowWatch ending() const;
    bool replaces(const WindowWatch &other) const;
    bool operator==(const WindowWatch &other) const;
    bool operator!=(const WindowWatch &other) const { return !(*this == other); }
};

struct Schedule {
    enum class Kind { Every, Once, Daily };

    static constexpr int kMinMinutes = 1;
    static constexpr int kMaxMinutes = 10080;
    static constexpr int kDailyGraceSeconds = 600;
    static constexpr int kOnceGraceSeconds = 3600;

    Kind kind = Kind::Every;
    int minutes = 0;
    QDateTime at;
    int hour = 0;
    int minute = 0;
    QList<int> weekdays;

    static Schedule every(int minutes);
    static Schedule once(const QDateTime &at);
    static Schedule daily(int hour, int minute, QList<int> weekdays = {});

    QDateTime next(const QDateTime &after, const QTimeZone &zone = {}) const;
    bool isMissed(const QDateTime &due, const QDateTime &now) const;
    bool operator==(const Schedule &other) const;
    bool operator!=(const Schedule &other) const { return !(*this == other); }
};

struct Trigger {
    enum class Kind { Window, Schedule };

    Kind kind = Kind::Schedule;
    WindowWatch window;
    Schedule schedule;

    static Trigger fromWindow(WindowWatch watch);
    static Trigger fromSchedule(Schedule schedule);
    bool isWindow() const { return kind == Kind::Window; }
    bool isSchedule() const { return kind == Kind::Schedule; }
    bool operator==(const Trigger &other) const;
    bool operator!=(const Trigger &other) const { return !(*this == other); }
};

enum class Result { None, Succeeded, Failed, Stopped };

struct Monitor {
    QString id;
    QString title;
    Trigger trigger;
    QString task;
    bool repeats = false;
    QDateTime nextCheck;
    bool confirming = false;
    bool armed = true;
    int minutesLost = 0;
    bool saidLost = false;
    int misses = 0;
    bool paused = false;
    Result lastResult = Result::None;

    QString symbol() const;
    bool operator==(const Monitor &other) const;
    bool operator!=(const Monitor &other) const { return !(*this == other); }
};

struct Observation {
    enum class Kind { Due, Window, Closed, Blocked };

    Kind kind = Kind::Due;
    Check check = Check::Waiting;
    QString showing;

    static Observation due();
    static Observation window(Check check, QString showing = {});
    static Observation closed();
    static Observation blocked();
    bool operator==(const Observation &other) const;
    bool operator!=(const Observation &other) const { return !(*this == other); }
};

struct News {
    enum class Kind { Due, Happened, Finished, Lost, Missed, Closed, Blocked, GaveUp };

    Kind kind = Kind::Due;
    QString showing;

    static News due();
    static News happened(QString showing = {});
    static News finished(QString showing = {});
    static News lost();
    static News missed();
    static News closed();
    static News blocked();
    static News gaveUp();
    bool ends() const;
    bool operator==(const News &other) const;
    bool operator!=(const News &other) const { return !(*this == other); }
};

enum class Outcome {
    // The assistant did it.
    Done,
    // Hexpert only told the user, or the assistant is asking them something.
    Told,
    Stopped,
    NothingYet,
    Failed,
};

struct WatchRequest {
    WatchPlan plan;
    QString title;
    QString task;
    bool repeats = false;

    bool operator==(const WatchRequest &other) const;
    bool operator!=(const WatchRequest &other) const { return !(*this == other); }
};

struct ScheduleRequest {
    Schedule schedule;
    QString title;
    QString task;
    bool repeats = false;

    bool operator==(const ScheduleRequest &other) const;
    bool operator!=(const ScheduleRequest &other) const { return !(*this == other); }
};

class Engine {
public:
    static constexpr int kMaxMonitors = 20;
    static constexpr int kConfirmationSeconds = 10;
    static constexpr int kPatienceMinutes = 30;
    static constexpr int kEarlyLimit = 10;
    static constexpr int kFailureLimit = 3;
    static constexpr int kStaleSeconds = 86400;

    explicit Engine(QList<Monitor> monitors = {});

    const QList<Monitor> &monitors() const { return m_monitors; }
    // Makes every watch due after Hexpert was closed, and returns what it dropped because that took too long.
    QList<Monitor> relaunch(const QDateTime &now);
    QList<Monitor> due(const QDateTime &now) const;
    std::optional<Monitor> add(const Trigger &trigger, const QString &title, const QString &task,
                               bool repeats, const QDateTime &now, QString *error = nullptr,
                               const QTimeZone &zone = {});
    std::optional<Monitor> remove(const QString &id);
    void setPaused(const QString &id, bool paused, const QDateTime &now, const QTimeZone &zone = {});
    // Makes a monitor due right away, also while it's paused.
    void runNow(const QString &id);
    bool isRequested(const QString &id) const { return m_requested.contains(id); }
    std::optional<News> observe(const QString &id, const Observation &observation,
                                const QDateTime &now, const QTimeZone &zone = {});
    std::optional<News> finish(const QString &id, const News &news, Outcome outcome);

    static QString message(const Monitor &monitor, const News &news);
    static QString summary(const Monitor &monitor, const QTimeZone &zone = {});
    static bool parseWatch(const QJsonObject &args, WatchRequest &out, QString *error = nullptr);
    static bool parseSchedule(const QJsonObject &args, const QDateTime &now, ScheduleRequest &out,
                              QString *error = nullptr, const QTimeZone &zone = {});

private:
    QList<Monitor> m_monitors;
    QSet<QString> m_requested;
};

QList<Monitor> load(const QString &path, QString *error = nullptr);
bool save(const QString &path, const QList<Monitor> &monitors, QString *error = nullptr);

}
