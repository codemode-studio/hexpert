#include "monitor.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <utility>

namespace Monitoring {

namespace {

constexpr int kMaxTitleLength = 80;
constexpr int kMaxShortTitleLength = 90;
constexpr int kMaxPlaceLength = 160;
constexpr int kMaxListedPlaces = 8;

void setError(QString *error, const QString &message) {
    if (error)
        *error = message;
}

const QSet<QString> &entryRoles() {
    static const QSet<QString> roles{
        QStringLiteral("table row"),
        QStringLiteral("table cell"),
        QStringLiteral("list item"),
        QStringLiteral("tree item"),
        QStringLiteral("link"),
        QStringLiteral("push button"),
        QStringLiteral("button"),
        QStringLiteral("menu item"),
        QStringLiteral("check menu item"),
        QStringLiteral("radio menu item"),
        QStringLiteral("combo box"),
        QStringLiteral("check box"),
        QStringLiteral("radio button"),
        QStringLiteral("toggle button"),
        QStringLiteral("page tab"),
        QStringLiteral("label"),
        QStringLiteral("static"),
        QStringLiteral("text"),
        QStringLiteral("heading"),
        QStringLiteral("image"),
        QStringLiteral("icon"),
    };
    return roles;
}

const QSet<QString> &pageRoles() {
    static const QSet<QString> roles{
        QStringLiteral("frame"),
        QStringLiteral("window"),
        QStringLiteral("dialog"),
        QStringLiteral("document web"),
        QStringLiteral("document frame"),
    };
    return roles;
}

bool isEntryRole(const QString &role) {
    return entryRoles().contains(role.toLower());
}

bool isPageRole(const QString &role) {
    return pageRoles().contains(role.toLower());
}

QString plainText(const QString &text) {
    return text.normalized(QString::NormalizationForm_C).toLower().simplified();
}

bool isWordCodePoint(char32_t cp) {
    return cp == U'%' || QChar::isLetterOrNumber(cp);
}

QString trimToWordChars(QStringView token) {
    qsizetype start = 0;
    qsizetype end = token.size();
    while (start < end) {
        char32_t cp = token[start].unicode();
        qsizetype step = 1;
        if (token[start].isHighSurrogate() && start + 1 < end && token[start + 1].isLowSurrogate()) {
            cp = QChar::surrogateToUcs4(token[start], token[start + 1]);
            step = 2;
        }
        if (isWordCodePoint(cp))
            break;
        start += step;
    }
    while (end > start) {
        char32_t cp = token[end - 1].unicode();
        qsizetype step = 1;
        if (token[end - 1].isLowSurrogate() && end - 2 >= start && token[end - 2].isHighSurrogate()) {
            cp = QChar::surrogateToUcs4(token[end - 2], token[end - 1]);
            step = 2;
        }
        if (isWordCodePoint(cp))
            break;
        end -= step;
    }
    return token.sliced(start, end - start).toString();
}

QStringList extractWords(const QString &text) {
    const QString lowered = text.normalized(QString::NormalizationForm_C).toLower();
    QStringList out;
    qsizetype pos = 0;
    const qsizetype n = lowered.size();
    while (pos < n) {
        while (pos < n && lowered[pos].isSpace())
            ++pos;
        const qsizetype start = pos;
        while (pos < n && !lowered[pos].isSpace())
            ++pos;
        if (pos > start) {
            const QString word = trimToWordChars(QStringView(lowered).sliced(start, pos - start));
            if (!word.isEmpty())
                out.append(word);
        }
    }
    return out;
}

bool isNumberToken(const QString &word) {
    static const QRegularExpression pattern(
        QStringLiteral(R"(\A\d[\d.,:]*(?:h|m|s|d|ms|min|sec|%)?\z)"),
        QRegularExpression::UseUnicodePropertiesOption);
    return pattern.match(word).hasMatch();
}

QStringList withoutNumbers(const QStringList &words) {
    qsizetype start = 0;
    qsizetype end = words.size();
    while (start < end && isNumberToken(words[start]))
        ++start;
    while (end > start && isNumberToken(words[end - 1]))
        --end;
    return words.mid(start, end - start);
}

bool isPartSeparator(QChar ch) {
    static const QString separators = QStringLiteral("\"()[]{},;\u00B7\u2022|=\n\u2014\u2013");
    return separators.contains(ch);
}

bool showsSign(const Sign &sign, const QString &text) {
    const bool ignoresNumbers = (sign.kind == Sign::Kind::Disappears);
    const QStringList whole = extractWords(sign.text);
    const QStringList named = ignoresNumbers ? withoutNumbers(whole) : whole;
    const QStringList wanted = named.isEmpty() ? whole : named;
    if (wanted.isEmpty())
        return false;
    const QString wantedJoined = QLatin1Char(' ') + wanted.join(QLatin1Char(' ')) + QLatin1Char(' ');

    qsizetype pos = 0;
    const qsizetype n = text.size();
    while (pos <= n) {
        const qsizetype start = pos;
        while (pos < n && !isPartSeparator(text[pos]))
            ++pos;
        if (pos > start) {
            const QStringList words = extractWords(text.mid(start, pos - start));
            if (words == wanted || withoutNumbers(words) == wanted)
                return true;
            if (wanted.size() > 1) {
                const QString joined = QLatin1Char(' ') + words.join(QLatin1Char(' ')) + QLatin1Char(' ');
                if (joined.contains(wantedJoined))
                    return true;
            }
        }
        ++pos;
    }
    return false;
}

struct EntryRange {
    qsizetype start = 0;
    qsizetype end = 0;
    bool contains(qsizetype index) const { return index >= start && index < end; }
};

EntryRange entryAround(const QList<Row> &rows, qsizetype index) {
    if (!isEntryRole(rows[index].role))
        return {index, index + 1};
    qsizetype top = index;
    while (top > 0) {
        qsizetype parent = -1;
        for (qsizetype i = top - 1; i >= 0; --i) {
            if (rows[i].depth < rows[top].depth) {
                parent = i;
                break;
            }
        }
        if (parent < 0 || !isEntryRole(rows[parent].role))
            break;
        top = parent;
    }
    qsizetype end = rows.size();
    for (qsizetype i = top + 1; i < rows.size(); ++i) {
        if (rows[i].depth <= rows[top].depth) {
            end = i;
            break;
        }
    }
    return {top, end};
}

struct Message {
    Q_DECLARE_TR_FUNCTIONS(Monitor)
};

QString lastingTitle(const QString &title) {
    static const QRegularExpression unreadCount(
        QStringLiteral(R"(\s*[-\x{2013}\x{2014}|\x{00B7}]?\s*\d+\+?\s+(?:new|unread)\s+(?:items?|messages?|notifications?))"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression leadingOrnament(
        QStringLiteral(R"(^(?:[\s*\x{2022}\x{25CF}!]|\(\d+\+?\))+)"));
    QString out = title;
    out.replace(unreadCount, QString{});
    out.replace(leadingOrnament, QString{});
    return out.trimmed();
}

QTimeZone effectiveZone(const QDateTime &dt, const QTimeZone &zone) {
    if (zone.isValid())
        return zone;
    if (dt.timeSpec() == Qt::TimeZone && dt.timeZone().isValid())
        return dt.timeZone();
    return QTimeZone::systemTimeZone();
}

QDateTime resolveDailyInstant(const QDate &day, const QTime &target, const QTimeZone &zone) {
    // PreferBefore picks the first occurrence on fall-back folds; for spring-forward gaps where
    // the wall clock skips over target, snap to the transition instant to match Foundation's .nextTime.
    const QDateTime resolved(day, target, zone, QDateTime::TransitionResolution::PreferBefore);
    if (resolved.isValid() && resolved.time() == target)
        return resolved;
    if (zone.hasTransitions()) {
        const QDateTime probe(day.addDays(-1), QTime(12, 0), zone);
        const auto tr = zone.nextTransition(probe);
        if (tr.atUtc.isValid()) {
            const QDateTime atZone = tr.atUtc.toTimeZone(zone);
            if (atZone.date() == day)
                return atZone;
        }
    }
    return QDateTime(day, target, zone);
}

QString argText(const QJsonObject &args, QLatin1StringView key) {
    const QJsonValue v = args.value(key);
    if (!v.isString())
        return {};
    return v.toString().simplified();
}

bool parseMinutes(const QJsonObject &args, QLatin1StringView key, std::optional<int> &out, QString *error) {
    out.reset();
    const QJsonValue v = args.value(key);
    if (!v.isDouble())
        return true;
    const double raw = v.toDouble();
    const double rounded = std::round(raw);
    if (!std::isfinite(raw) || rounded < Schedule::kMinMinutes || rounded > Schedule::kMaxMinutes) {
        setError(error, QStringLiteral("Pass %1 between %2 and %3.")
                            .arg(QString(key))
                            .arg(Schedule::kMinMinutes)
                            .arg(Schedule::kMaxMinutes));
        return false;
    }
    out = static_cast<int>(rounded);
    return true;
}

bool parseTitle(const QJsonObject &args, QString &out, QString *error) {
    const QString title = argText(args, QLatin1StringView("title"));
    if (title.isEmpty()) {
        setError(error, QStringLiteral("Pass title."));
        return false;
    }
    out = title.left(kMaxTitleLength);
    return true;
}

const QStringList &englishDayNames() {
    static const QStringList days{
        QStringLiteral("Sunday"),
        QStringLiteral("Monday"),
        QStringLiteral("Tuesday"),
        QStringLiteral("Wednesday"),
        QStringLiteral("Thursday"),
        QStringLiteral("Friday"),
        QStringLiteral("Saturday"),
    };
    return days;
}

QDateTime parseIsoDateTime(const QJsonValue &value) {
    if (!value.isString())
        return {};
    const QString text = value.toString();
    QDateTime dt = QDateTime::fromString(text, Qt::ISODateWithMs);
    if (!dt.isValid())
        dt = QDateTime::fromString(text, Qt::ISODate);
    return dt;
}

QString formatIsoDateTime(const QDateTime &dt) {
    return dt.toUTC().toString(Qt::ISODateWithMs);
}

bool readStrictInt(const QJsonValue &value, int &out) {
    if (!value.isDouble())
        return false;
    const double d = value.toDouble();
    if (!std::isfinite(d) || std::floor(d) != d)
        return false;
    if (d < std::numeric_limits<int>::min() || d > std::numeric_limits<int>::max())
        return false;
    out = static_cast<int>(d);
    return true;
}

QJsonObject toJson(const Sign &sign) {
    return QJsonObject{
        {QStringLiteral("kind"), sign.kind == Sign::Kind::Disappears ? QStringLiteral("disappears") : QStringLiteral("appears")},
        {QStringLiteral("text"), sign.text},
    };
}

bool fromJson(const QJsonObject &obj, Sign &out) {
    const QString kind = obj.value(QStringLiteral("kind")).toString();
    const QString text = obj.value(QStringLiteral("text")).toString();
    if (text.isEmpty())
        return false;
    if (kind == QLatin1StringView("disappears"))
        out = Sign::disappears(text);
    else if (kind == QLatin1StringView("appears"))
        out = Sign::appears(text);
    else
        return false;
    return true;
}

QJsonObject toJson(const Window &w) {
    return QJsonObject{
        {QStringLiteral("target"), w.target},
        {QStringLiteral("window_id"), w.windowId},
        {QStringLiteral("app"), w.app},
        {QStringLiteral("title"), w.title},
        {QStringLiteral("terminal"), w.terminal},
    };
}

bool fromJson(const QJsonObject &obj, Window &out) {
    const QJsonValue target = obj.value(QStringLiteral("target"));
    const QJsonValue windowId = obj.value(QStringLiteral("window_id"));
    if (!target.isObject() || !windowId.isString() || windowId.toString().isEmpty())
        return false;
    const QJsonValue app = obj.value(QStringLiteral("app"));
    const QJsonValue title = obj.value(QStringLiteral("title"));
    if ((!app.isUndefined() && !app.isString()) || (!title.isUndefined() && !title.isString()))
        return false;
    out.target = target.toObject();
    out.windowId = windowId.toString();
    out.app = app.toString();
    out.title = title.toString();
    out.terminal = obj.value(QStringLiteral("terminal")).toBool(false);
    return true;
}

QJsonObject toJson(const WatchPlan &plan) {
    QJsonObject obj{
        {QStringLiteral("window_id"), plan.windowId},
        {QStringLiteral("sign"), toJson(plan.sign)},
        {QStringLiteral("minutes"), plan.minutes},
    };
    if (!plan.item.isEmpty())
        obj.insert(QStringLiteral("item"), plan.item);
    if (!plan.during.isEmpty())
        obj.insert(QStringLiteral("during"), plan.during);
    return obj;
}

bool fromJson(const QJsonObject &obj, WatchPlan &out) {
    const QJsonValue windowId = obj.value(QStringLiteral("window_id"));
    const QJsonValue signVal = obj.value(QStringLiteral("sign"));
    int minutes = 0;
    if (!windowId.isString() || windowId.toString().isEmpty() || !signVal.isObject()
        || !readStrictInt(obj.value(QStringLiteral("minutes")), minutes)
        || minutes < Schedule::kMinMinutes || minutes > Schedule::kMaxMinutes)
        return false;
    Sign sign;
    if (!fromJson(signVal.toObject(), sign))
        return false;
    const QJsonValue item = obj.value(QStringLiteral("item"));
    if (!item.isUndefined() && !item.isNull() && !item.isString())
        return false;
    out.windowId = windowId.toString();
    out.item = item.toString();
    out.during = obj.value(QStringLiteral("during")).toString();
    out.sign = std::move(sign);
    out.minutes = minutes;
    return true;
}

QJsonObject toJson(const Schedule &s) {
    switch (s.kind) {
    case Schedule::Kind::Every:
        return QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("every")},
            {QStringLiteral("minutes"), s.minutes},
        };
    case Schedule::Kind::Once:
        return QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("once")},
            {QStringLiteral("at"), formatIsoDateTime(s.at)},
        };
    case Schedule::Kind::Daily: {
        QJsonArray days;
        for (int day : s.weekdays)
            days.append(day);
        return QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("daily")},
            {QStringLiteral("hour"), s.hour},
            {QStringLiteral("minute"), s.minute},
            {QStringLiteral("weekdays"), days},
        };
    }
    }
    return {};
}

bool fromJson(const QJsonObject &obj, Schedule &out) {
    const QString kind = obj.value(QStringLiteral("kind")).toString();
    if (kind == QLatin1StringView("every")) {
        int minutes = 0;
        if (!readStrictInt(obj.value(QStringLiteral("minutes")), minutes)
            || minutes < Schedule::kMinMinutes || minutes > Schedule::kMaxMinutes)
            return false;
        out = Schedule::every(minutes);
        return true;
    }
    if (kind == QLatin1StringView("once")) {
        const QDateTime at = parseIsoDateTime(obj.value(QStringLiteral("at")));
        if (!at.isValid())
            return false;
        out = Schedule::once(at);
        return true;
    }
    if (kind == QLatin1StringView("daily")) {
        int hour = -1;
        int minute = -1;
        if (!readStrictInt(obj.value(QStringLiteral("hour")), hour)
            || !readStrictInt(obj.value(QStringLiteral("minute")), minute)
            || hour < 0 || hour >= 24 || minute < 0 || minute >= 60)
            return false;
        QList<int> weekdays;
        const QJsonValue daysVal = obj.value(QStringLiteral("weekdays"));
        if (!daysVal.isUndefined() && !daysVal.isNull()) {
            if (!daysVal.isArray())
                return false;
            const QJsonArray arr = daysVal.toArray();
            for (const QJsonValue &entry : arr) {
                int day = 0;
                if (!readStrictInt(entry, day) || day < 1 || day > 7)
                    return false;
                weekdays.append(day);
            }
        }
        out = Schedule::daily(hour, minute, std::move(weekdays));
        return true;
    }
    return false;
}

const QStringList &resultNames() {
    static const QStringList names{{}, QStringLiteral("succeeded"), QStringLiteral("failed"), QStringLiteral("stopped")};
    return names;
}

QJsonObject toJson(const Monitor &m) {
    QJsonObject trigger;
    if (m.trigger.isWindow()) {
        trigger = QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("window")},
            {QStringLiteral("plan"), toJson(m.trigger.window.plan)},
            {QStringLiteral("window"), toJson(m.trigger.window.window)},
        };
    } else {
        trigger = QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("schedule")},
            {QStringLiteral("schedule"), toJson(m.trigger.schedule)},
        };
    }
    QJsonObject obj{
        {QStringLiteral("id"), m.id},
        {QStringLiteral("title"), m.title},
        {QStringLiteral("trigger"), trigger},
        {QStringLiteral("repeats"), m.repeats},
        {QStringLiteral("next_check"), formatIsoDateTime(m.nextCheck)},
        {QStringLiteral("confirming"), m.confirming},
        {QStringLiteral("armed"), m.armed},
        {QStringLiteral("minutes_lost"), m.minutesLost},
        {QStringLiteral("said_lost"), m.saidLost},
        {QStringLiteral("misses"), m.misses},
    };
    if (!m.task.isEmpty())
        obj.insert(QStringLiteral("task"), m.task);
    if (m.paused)
        obj.insert(QStringLiteral("paused"), true);
    if (m.lastResult != Result::None)
        obj.insert(QStringLiteral("last_result"), resultNames().value(static_cast<int>(m.lastResult)));
    return obj;
}

bool fromJson(const QJsonObject &obj, Monitor &out) {
    const QJsonValue idVal = obj.value(QStringLiteral("id"));
    const QJsonValue titleVal = obj.value(QStringLiteral("title"));
    const QJsonValue triggerVal = obj.value(QStringLiteral("trigger"));
    const QDateTime nextCheck = parseIsoDateTime(obj.value(QStringLiteral("next_check")));
    if (!idVal.isString() || idVal.toString().isEmpty()
        || !titleVal.isString() || titleVal.toString().isEmpty()
        || !triggerVal.isObject() || !nextCheck.isValid())
        return false;

    const QJsonValue taskVal = obj.value(QStringLiteral("task"));
    if (!taskVal.isUndefined() && !taskVal.isNull() && !taskVal.isString())
        return false;

    const QJsonObject triggerObj = triggerVal.toObject();
    const QString triggerKind = triggerObj.value(QStringLiteral("kind")).toString();
    Trigger trigger;
    if (triggerKind == QLatin1StringView("window")) {
        const QJsonValue planVal = triggerObj.value(QStringLiteral("plan"));
        const QJsonValue windowVal = triggerObj.value(QStringLiteral("window"));
        if (!planVal.isObject() || !windowVal.isObject())
            return false;
        WatchPlan plan;
        Window window;
        if (!fromJson(planVal.toObject(), plan) || !fromJson(windowVal.toObject(), window))
            return false;
        trigger = Trigger::fromWindow(WindowWatch{std::move(plan), std::move(window)});
    } else if (triggerKind == QLatin1StringView("schedule")) {
        const QJsonValue schedVal = triggerObj.value(QStringLiteral("schedule"));
        if (!schedVal.isObject())
            return false;
        Schedule sched;
        if (!fromJson(schedVal.toObject(), sched))
            return false;
        trigger = Trigger::fromSchedule(std::move(sched));
    } else {
        return false;
    }

    int minutesLost = 0;
    if (obj.contains(QStringLiteral("minutes_lost"))) {
        if (!readStrictInt(obj.value(QStringLiteral("minutes_lost")), minutesLost) || minutesLost < 0)
            return false;
    }
    int misses = 0;
    if (obj.contains(QStringLiteral("misses"))) {
        if (!readStrictInt(obj.value(QStringLiteral("misses")), misses) || misses < 0)
            return false;
    }

    out.id = idVal.toString();
    out.title = titleVal.toString();
    out.trigger = std::move(trigger);
    out.task = taskVal.toString();
    out.repeats = obj.value(QStringLiteral("repeats")).toBool(false);
    out.nextCheck = nextCheck;
    out.confirming = obj.value(QStringLiteral("confirming")).toBool(false);
    out.armed = obj.value(QStringLiteral("armed")).toBool(true);
    out.minutesLost = minutesLost;
    out.saidLost = obj.value(QStringLiteral("said_lost")).toBool(false);
    out.misses = misses;
    out.paused = obj.value(QStringLiteral("paused")).toBool(false);
    out.lastResult = static_cast<Result>(std::max<qsizetype>(0, resultNames().indexOf(obj.value(QStringLiteral("last_result")).toString())));
    return true;
}

bool ensureParentDirectory(const QString &filePath) {
    const QString parent = QFileInfo(filePath).absolutePath();
    if (QDir(parent).exists())
        return true;
    return QDir().mkpath(parent);
}

}

Sign Sign::disappears(QString text) {
    return {Kind::Disappears, std::move(text)};
}

Sign Sign::appears(QString text) {
    return {Kind::Appears, std::move(text)};
}

bool Sign::operator==(const Sign &other) const {
    return kind == other.kind && text == other.text;
}

bool Row::operator==(const Row &other) const {
    return depth == other.depth && role == other.role && text == other.text;
}

bool WindowContent::isLoading() const {
    return loading || rows.isEmpty();
}

std::optional<QStringList> WindowContent::places(const Sign &sign, const QString &item) const {
    QList<EntryRange> entries;
    if (!item.isEmpty()) {
        const QString name = plainText(item);
        if (name.isEmpty())
            return std::nullopt;
        for (qsizetype i = 0; i < rows.size(); ++i) {
            if (isPageRole(rows[i].role) || !plainText(rows[i].text).contains(name))
                continue;
            const EntryRange entry = entryAround(rows, i);
            if (entries.isEmpty() || !entries.last().contains(entry.start))
                entries.append(entry);
        }
        if (entries.isEmpty())
            return std::nullopt;
        QList<EntryRange> matching;
        for (const EntryRange &entry : entries) {
            for (qsizetype i = entry.start; i < entry.end; ++i) {
                if (showsSign(sign, rows[i].text)) {
                    matching.append(entry);
                    break;
                }
            }
        }
        entries = std::move(matching);
    } else {
        for (qsizetype i = 0; i < rows.size(); ++i) {
            if (isPageRole(rows[i].role) || !showsSign(sign, rows[i].text))
                continue;
            const EntryRange entry = entryAround(rows, i);
            if (entries.isEmpty() || !entries.last().contains(entry.start))
                entries.append(entry);
        }
    }

    QStringList result;
    result.reserve(entries.size());
    for (const EntryRange &entry : entries)
        result.append(rows[entry.start].text.trimmed().left(kMaxPlaceLength));
    return result;
}

bool Window::sameWindow(const Window &other) const {
    return !windowId.isEmpty() && windowId == other.windowId;
}

bool Window::sameView(const Window &other) const {
    if (!sameWindow(other))
        return false;
    if (title == other.title || terminal || other.terminal)
        return true;
    const QString left = lastingTitle(title);
    return !left.isEmpty() && left == lastingTitle(other.title);
}

QString Window::shortTitle() const {
    const QString name = title.simplified();
    if (name.isEmpty())
        return app;
    if (name.size() > kMaxShortTitleLength)
        return name.left(kMaxShortTitleLength) + QChar(0x2026);
    return name;
}

QString Window::displayName() const {
    const QString name = shortTitle();
    if (name == app)
        return app;
    if (app.isEmpty())
        return QStringLiteral("\u201C%1\u201D").arg(name);
    return QStringLiteral("\u201C%1\u201D (%2)").arg(name, app);
}

Window Window::retitled(const QString &newTitle) const {
    Window copy = *this;
    copy.title = newTitle;
    return copy;
}

bool Window::operator==(const Window &other) const {
    return target == other.target && windowId == other.windowId && app == other.app
        && title == other.title && terminal == other.terminal;
}

bool WatchPlan::operator==(const WatchPlan &other) const {
    return windowId == other.windowId && item == other.item && sign == other.sign
        && minutes == other.minutes && during == other.during;
}

std::optional<WindowWatch> WindowWatch::create(const WatchPlan &plan, const Window &window,
                                               const WindowContent &content, QString *error) {
    const auto sign = plan.during.isEmpty() ? plan.sign : Sign::disappears(plan.during);
    const auto found = content.places(sign, plan.item);
    if (!found.has_value()) {
        setError(error, QStringLiteral("\u201C%1\u201D isn't in that window. Read the window and copy the name exactly.")
                            .arg(plan.item));
        return std::nullopt;
    }
    switch (sign.kind) {
    case Sign::Kind::Appears:
        if (!found->isEmpty()) {
            setError(error, QStringLiteral("\u201C%1\u201D is already shown. Check whether it has already happened, or pass different text.")
                                .arg(sign.text));
            return std::nullopt;
        }
        break;
    case Sign::Kind::Disappears:
        if (found->isEmpty()) {
            const QString onRow = plan.item.isEmpty()
                ? QString{}
                : QStringLiteral(" on the same row as \u201C%1\u201D").arg(plan.item);
            setError(error, QStringLiteral("\u201C%1\u201D isn't shown%2. Read the window and copy text that is there now and goes away when it's done.")
                                .arg(sign.text, onRow));
            return std::nullopt;
        }
        if (plan.item.isEmpty() && found->size() != 1) {
            const QStringList listed = found->mid(0, kMaxListedPlaces);
            setError(error, QStringLiteral("\u201C%1\u201D is in %2 places. Pass item with the name of the one to watch:\n%3")
                                .arg(sign.text)
                                .arg(found->size())
                                .arg(listed.join(QLatin1Char('\n'))));
            return std::nullopt;
        }
        break;
    }
    if (error)
        error->clear();
    return WindowWatch{plan, window};
}

Check WindowWatch::check(const WindowContent &content, const Window &current) const {
    if (content.isLoading())
        return Check::OutOfView;
    const auto found = content.places(plan.sign, plan.item);
    if (!found.has_value())
        return Check::OutOfView;
    if (!plan.during.isEmpty()) {
        if (plan.item.isEmpty() && !window.sameView(current))
            return Check::OutOfView;
        if (!found->isEmpty())
            return Check::Happened;
        if (!content.places(Sign::disappears(plan.during), plan.item).value_or(QStringList{}).isEmpty())
            return Check::Waiting;
        return !plan.item.isEmpty() || content.complete ? Check::Ended : Check::OutOfView;
    }
    switch (plan.sign.kind) {
    case Sign::Kind::Appears:
        return found->isEmpty() ? Check::Waiting : Check::Happened;
    case Sign::Kind::Disappears:
        if (!found->isEmpty())
            return Check::Waiting;
        return (!plan.item.isEmpty() || (content.complete && window.sameView(current)))
            ? Check::Happened
            : Check::OutOfView;
    }
    return Check::OutOfView;
}

WindowWatch WindowWatch::ending() const {
    auto watch = *this;
    watch.plan.sign = Sign::disappears(watch.plan.during);
    watch.plan.during.clear();
    return watch;
}

bool WindowWatch::replaces(const WindowWatch &other) const {
    return window.sameWindow(other.window) && plan.item == other.plan.item;
}

bool WindowWatch::operator==(const WindowWatch &other) const {
    return plan == other.plan && window == other.window;
}

Schedule Schedule::every(int minutes) {
    Schedule s;
    s.kind = Kind::Every;
    s.minutes = minutes;
    return s;
}

Schedule Schedule::once(const QDateTime &at) {
    Schedule s;
    s.kind = Kind::Once;
    s.at = at;
    return s;
}

Schedule Schedule::daily(int hour, int minute, QList<int> weekdays) {
    Schedule s;
    s.kind = Kind::Daily;
    s.hour = hour;
    s.minute = minute;
    s.weekdays = std::move(weekdays);
    return s;
}

QDateTime Schedule::next(const QDateTime &after, const QTimeZone &zone) const {
    if (!after.isValid())
        return {};
    switch (kind) {
    case Kind::Every:
        return minutes > 0 ? after.addSecs(qint64(minutes) * 60) : QDateTime{};
    case Kind::Once:
        return (at.isValid() && at > after) ? at : QDateTime{};
    case Kind::Daily: {
        if (hour < 0 || hour >= 24 || minute < 0 || minute >= 60)
            return {};
        const QTimeZone tz = effectiveZone(after, zone);
        const QDateTime localAfter = after.toTimeZone(tz);
        const QDate startDate = localAfter.date();
        const QTime target(hour, minute, 0);
        for (int offset = 0; offset <= 8; ++offset) {
            const QDate day = startDate.addDays(offset);
            const int weekday = (day.dayOfWeek() % 7) + 1;
            if (!weekdays.isEmpty() && !weekdays.contains(weekday))
                continue;
            const QDateTime candidate = resolveDailyInstant(day, target, tz);
            if (candidate.isValid() && candidate > after)
                return candidate;
        }
        return {};
    }
    }
    return {};
}

bool Schedule::isMissed(const QDateTime &due, const QDateTime &now) const {
    if (kind == Kind::Every || !due.isValid() || !now.isValid())
        return false;
    return due.secsTo(now) > (kind == Kind::Daily ? kDailyGraceSeconds : kOnceGraceSeconds);
}

bool Schedule::operator==(const Schedule &other) const {
    if (kind != other.kind)
        return false;
    switch (kind) {
    case Kind::Every:
        return minutes == other.minutes;
    case Kind::Once:
        return at == other.at;
    case Kind::Daily:
        return hour == other.hour && minute == other.minute && weekdays == other.weekdays;
    }
    return false;
}

Trigger Trigger::fromWindow(WindowWatch watch) {
    Trigger t;
    t.kind = Kind::Window;
    t.window = std::move(watch);
    return t;
}

Trigger Trigger::fromSchedule(Schedule sched) {
    Trigger t;
    t.kind = Kind::Schedule;
    t.schedule = std::move(sched);
    return t;
}

bool Trigger::operator==(const Trigger &other) const {
    if (kind != other.kind)
        return false;
    return isWindow() ? window == other.window : schedule == other.schedule;
}

QString Monitor::symbol() const {
    return trigger.isWindow() ? QStringLiteral("eye") : QStringLiteral("clock");
}

bool Monitor::operator==(const Monitor &other) const {
    return id == other.id && title == other.title && trigger == other.trigger
        && task == other.task && repeats == other.repeats && nextCheck == other.nextCheck
        && confirming == other.confirming && armed == other.armed
        && minutesLost == other.minutesLost && saidLost == other.saidLost
        && misses == other.misses && paused == other.paused && lastResult == other.lastResult;
}

Observation Observation::due() {
    return {Kind::Due, Check::Waiting, {}};
}

Observation Observation::window(Check check, QString showing) {
    return {Kind::Window, check, std::move(showing)};
}

Observation Observation::closed() {
    return {Kind::Closed, Check::Waiting, {}};
}

Observation Observation::blocked() {
    return {Kind::Blocked, Check::Waiting, {}};
}

bool Observation::operator==(const Observation &other) const {
    return kind == other.kind && check == other.check && showing == other.showing;
}

News News::due() {
    return {Kind::Due, {}};
}

News News::happened(QString showing) {
    return {Kind::Happened, std::move(showing)};
}

News News::finished(QString showing) {
    return {Kind::Finished, std::move(showing)};
}

News News::lost() {
    return {Kind::Lost, {}};
}

News News::missed() {
    return {Kind::Missed, {}};
}

News News::closed() {
    return {Kind::Closed, {}};
}

News News::blocked() {
    return {Kind::Blocked, {}};
}

News News::gaveUp() {
    return {Kind::GaveUp, {}};
}

bool News::ends() const {
    return kind == Kind::Missed || kind == Kind::Closed || kind == Kind::Blocked || kind == Kind::GaveUp;
}

bool News::operator==(const News &other) const {
    return kind == other.kind && showing == other.showing;
}

bool WatchRequest::operator==(const WatchRequest &other) const {
    return plan == other.plan && title == other.title && task == other.task
        && repeats == other.repeats;
}

bool ScheduleRequest::operator==(const ScheduleRequest &other) const {
    return schedule == other.schedule && title == other.title && task == other.task
        && repeats == other.repeats;
}

Engine::Engine(QList<Monitor> monitors) : m_monitors(std::move(monitors)) {}

QList<Monitor> Engine::relaunch(const QDateTime &now) {
    QList<Monitor> outdated;
    for (const Monitor &m : std::as_const(m_monitors)) {
        const bool expires = !m.paused && (m.trigger.isWindow() || m.trigger.schedule.kind == Schedule::Kind::Once);
        if (expires && m.nextCheck.secsTo(now) > kStaleSeconds)
            outdated.append(m);
    }
    m_monitors.removeIf([&outdated](const Monitor &m) { return outdated.contains(m); });
    for (Monitor &m : m_monitors) {
        if (m.trigger.isWindow()) {
            m.nextCheck = now;
            m.confirming = false;
        }
    }
    return outdated;
}

QList<Monitor> Engine::due(const QDateTime &now) const {
    QList<Monitor> out;
    if (!now.isValid())
        return out;
    for (const Monitor &m : m_monitors) {
        if (m_requested.contains(m.id) || (!m.paused && m.nextCheck.isValid() && m.nextCheck <= now))
            out.append(m);
    }
    std::stable_sort(out.begin(), out.end(), [](const Monitor &a, const Monitor &b) {
        return a.nextCheck < b.nextCheck;
    });
    return out;
}

std::optional<Monitor> Engine::add(const Trigger &trigger, const QString &title, const QString &task,
                                   bool repeats, const QDateTime &now, QString *error,
                                   const QTimeZone &zone) {
    QDateTime next;
    QList<Monitor> remaining = m_monitors;
    if (trigger.isWindow()) {
        if (!now.isValid()) {
            setError(error, QStringLiteral("That time has already passed."));
            return std::nullopt;
        }
        next = now.addSecs(qint64(trigger.window.plan.minutes) * 60);
        remaining.erase(std::remove_if(remaining.begin(), remaining.end(), [&](const Monitor &existing) {
            return existing.trigger.isWindow() && trigger.window.replaces(existing.trigger.window);
        }), remaining.end());
    } else {
        next = trigger.schedule.next(now, zone);
        if (!next.isValid()) {
            setError(error, QStringLiteral("That time has already passed."));
            return std::nullopt;
        }
    }

    if (remaining.size() >= kMaxMonitors) {
        setError(error, QStringLiteral("Hexpert is already keeping up with %1 things. Stop one first.")
                            .arg(remaining.size()));
        return std::nullopt;
    }

    int maxNumber = 0;
    for (const Monitor &existing : std::as_const(m_monitors)) {
        if (existing.id.size() > 1) {
            bool ok = false;
            const QString suffix = existing.id.mid(1);
            const int num = suffix.toInt(&ok);
            if (ok && suffix.trimmed() == suffix && num > maxNumber)
                maxNumber = num;
        }
    }

    Monitor monitor;
    monitor.id = QStringLiteral("m%1").arg(maxNumber + 1);
    monitor.title = title;
    monitor.trigger = trigger;
    monitor.task = task;
    monitor.repeats = repeats;
    monitor.nextCheck = next;

    remaining.append(monitor);
    m_monitors = std::move(remaining);
    if (error)
        error->clear();
    return monitor;
}

std::optional<Monitor> Engine::remove(const QString &id) {
    m_requested.remove(id);
    for (qsizetype i = 0; i < m_monitors.size(); ++i) {
        if (m_monitors[i].id == id) {
            Monitor removed = std::move(m_monitors[i]);
            m_monitors.removeAt(i);
            return removed;
        }
    }
    return std::nullopt;
}

void Engine::setPaused(const QString &id, bool paused, const QDateTime &now, const QTimeZone &zone) {
    for (Monitor &m : m_monitors) {
        if (m.id != id || m.paused == paused)
            continue;
        if (!paused) {
            const QDateTime next = m.trigger.isWindow() ? now : m.trigger.schedule.next(now, zone);
            if (!next.isValid())
                return;
            m.nextCheck = next;
            m.confirming = false;
            m.minutesLost = 0;
        }
        m.paused = paused;
    }
}

void Engine::runNow(const QString &id) {
    for (const Monitor &m : std::as_const(m_monitors))
        if (m.id == id)
            m_requested.insert(id);
}

std::optional<News> Engine::observe(const QString &id, const Observation &observation,
                                    const QDateTime &now, const QTimeZone &zone) {
    qsizetype index = -1;
    for (qsizetype i = 0; i < m_monitors.size(); ++i) {
        if (m_monitors[i].id == id) {
            index = i;
            break;
        }
    }
    if (index < 0)
        return std::nullopt;

    const bool requested = m_requested.remove(id);
    Monitor &m = m_monitors[index];
    if (m.trigger.isSchedule()) {
        const QDateTime dueTime = m.nextCheck;
        const QDateTime next = m.trigger.schedule.next(now, zone);
        // Until the run is over, a one-time task stays planned in case Hexpert quits halfway.
        m.nextCheck = next.isValid() ? next : now.addSecs(600);
        if (requested || !m.trigger.schedule.isMissed(dueTime, now))
            return News::due();
        return m.trigger.schedule.kind == Schedule::Kind::Once ? std::optional(News::missed()) : std::nullopt;
    }

    const WindowWatch &watch = m.trigger.window;
    m.nextCheck = now.addSecs(qint64(watch.plan.minutes) * 60);
    switch (observation.kind) {
    case Observation::Kind::Due:
        return std::nullopt;
    case Observation::Kind::Closed:
        return News::closed();
    case Observation::Kind::Blocked:
        return News::blocked();
    case Observation::Kind::Window:
        switch (observation.check) {
        case Check::Waiting:
            if (!watch.plan.during.isEmpty())
                m.misses = 0;
            m.armed = true;
            m.confirming = false;
            m.minutesLost = 0;
            return std::nullopt;
        case Check::OutOfView:
            m.confirming = false;
            m.minutesLost += watch.plan.minutes;
            if (m.minutesLost < kPatienceMinutes || m.saidLost)
                return std::nullopt;
            m.saidLost = true;
            return News::lost();
        case Check::Happened:
        case Check::Ended:
            m.minutesLost = 0;
            if (!m.armed && observation.check != Check::Ended)
                return std::nullopt;
            if (!m.confirming) {
                m.confirming = true;
                m.nextCheck = now.addSecs(kConfirmationSeconds);
                return std::nullopt;
            }
            m.confirming = false;
            // The next prompt can be up before this one was seen gone, so it looks again soon, and ever later while one stays.
            if (!watch.plan.during.isEmpty())
                m.nextCheck = now.addSecs(kConfirmationSeconds * (qint64(1) << std::min(m.misses, kEarlyLimit)));
            return observation.check == Check::Ended ? News::finished(observation.showing) : News::happened(observation.showing);
        }
        break;
    }
    return std::nullopt;
}

std::optional<News> Engine::finish(const QString &id, const News &news, Outcome outcome) {
    if (news.kind == News::Kind::Lost)
        return std::nullopt;
    qsizetype index = -1;
    for (qsizetype i = 0; i < m_monitors.size(); ++i) {
        if (m_monitors[i].id == id) {
            index = i;
            break;
        }
    }
    if (index < 0)
        return std::nullopt;

    Monitor &m = m_monitors[index];
    const bool isWindow = m.trigger.isWindow();
    const bool answersPrompts = isWindow && !m.trigger.window.plan.during.isEmpty();
    const bool workEnded = news.kind == News::Kind::Finished && outcome != Outcome::NothingYet;
    switch (outcome) {
    case Outcome::Done:
        m.misses = answersPrompts ? m.misses + 1 : 0;
        m.lastResult = Result::Succeeded;
        break;
    case Outcome::Told:
        m.misses = answersPrompts ? m.misses + 1 : 0;
        m.lastResult = Result::None;
        break;
    case Outcome::Stopped:
        m.misses = answersPrompts ? m.misses + 1 : 0;
        m.lastResult = Result::Stopped;
        break;
    case Outcome::NothingYet:
        m.misses = isWindow ? m.misses + 1 : 0;
        if (!isWindow)
            m.lastResult = Result::Succeeded;
        break;
    case Outcome::Failed:
        m.misses += 1;
        m.lastResult = Result::Failed;
        break;
    }

    const bool keepsWaiting = isWindow && outcome == Outcome::NothingYet;
    if (news.ends() || workEnded || (!m.repeats && !keepsWaiting)) {
        m_monitors.removeAt(index);
        return std::nullopt;
    }
    if (m.misses >= (outcome == Outcome::Failed ? kFailureLimit : kEarlyLimit)) {
        m_monitors.removeAt(index);
        return News::gaveUp();
    }
    if (isWindow && !keepsWaiting && (!answersPrompts || outcome == Outcome::Stopped))
        m.armed = false;
    return std::nullopt;
}

QString Engine::message(const Monitor &monitor, const News &news) {
    if (news.kind == News::Kind::GaveUp) {
        return Message::tr("%1: Hexpert stopped, because it didn't work several times in a row.")
            .arg(monitor.title);
    }
    if (news.kind == News::Kind::Missed)
        return Message::tr("%1: the time for this passed while Hexpert was closed or the computer was asleep, so it didn't run.")
            .arg(monitor.title);
    if (monitor.trigger.isWindow()) {
        const WindowWatch &watch = monitor.trigger.window;
        switch (news.kind) {
        case News::Kind::Happened:
            if (watch.plan.sign.kind == Sign::Kind::Disappears) {
                return Message::tr("%1: “%2” is no longer shown in %3.")
                    .arg(monitor.title, watch.plan.sign.text, watch.window.app);
            }
            return Message::tr("%1: “%2” is now shown in %3.")
                .arg(monitor.title, watch.plan.sign.text, watch.window.app);
        case News::Kind::Finished: {
            auto ended = monitor;
            ended.trigger = Trigger::fromWindow(watch.ending());
            return message(ended, News::happened());
        }
        case News::Kind::Lost:
            return Message::tr("%1: it hasn't been in view in %2 for a while. Hexpert keeps checking in case it comes back.")
                .arg(monitor.title, watch.window.app);
        case News::Kind::Closed:
            return Message::tr("%1: its %2 window was closed, so Hexpert stopped watching.")
                .arg(monitor.title, watch.window.app);
        case News::Kind::Blocked:
            return Message::tr("%1: Hexpert may no longer use %2, so it stopped watching.")
                .arg(monitor.title, watch.window.app);
        case News::Kind::Due:
        case News::Kind::Missed:
        case News::Kind::GaveUp:
            break;
        }
    }
    return Message::tr("%1: it's time.").arg(monitor.title);
}

QString Engine::summary(const Monitor &monitor, const QTimeZone &zone) {
    QString when;
    if (monitor.trigger.isWindow()) {
        const WindowWatch &watch = monitor.trigger.window;
        when = QStringLiteral("watching %1 every %2 min")
                   .arg(watch.window.displayName())
                   .arg(watch.plan.minutes);
    } else {
        const Schedule &s = monitor.trigger.schedule;
        switch (s.kind) {
        case Schedule::Kind::Every:
            when = QStringLiteral("every %1 min").arg(s.minutes);
            break;
        case Schedule::Kind::Once:
            when = QStringLiteral("once");
            break;
        case Schedule::Kind::Daily: {
            const QString clock = QStringLiteral("%1:%2 ")
                                      .arg(s.hour, 2, 10, QLatin1Char('0'))
                                      .arg(s.minute, 2, 10, QLatin1Char('0'));
            if (s.weekdays.isEmpty()) {
                when = clock + QStringLiteral("every day");
            } else {
                QStringList names;
                const QStringList &dayNames = englishDayNames();
                for (int d : s.weekdays) {
                    if (d >= 1 && d <= 7)
                        names.append(dayNames[d - 1]);
                }
                when = clock + names.join(QStringLiteral(", "));
            }
            break;
        }
        }
    }

    const QTimeZone tz = effectiveZone(monitor.nextCheck, zone);
    const QDateTime localNext = monitor.nextCheck.isValid() ? monitor.nextCheck.toTimeZone(tz) : QDateTime{};
    const QString nextText = localNext.isValid()
        ? QLocale::c().toString(localNext, QStringLiteral("MMM d, yyyy HH:mm"))
        : QStringLiteral("unknown");
    return QStringLiteral("%1: %2 (%3, %4)").arg(monitor.id, monitor.title, when,
        monitor.paused ? QStringLiteral("paused") : QStringLiteral("next ") + nextText);
}

bool Engine::parseWatch(const QJsonObject &args, WatchRequest &out, QString *error) {
    const QString windowId = argText(args, QLatin1StringView("window_id"));
    if (windowId.isEmpty()) {
        setError(error, QStringLiteral("Pass window_id."));
        return false;
    }

    const QString whileShown = argText(args, QLatin1StringView("while_shown"));
    const QString untilShown = argText(args, QLatin1StringView("until_shown"));
    const QString task = argText(args, QLatin1StringView("task"));
    const bool answersPrompts = !whileShown.isEmpty() && !untilShown.isEmpty();
    if (whileShown.isEmpty() && untilShown.isEmpty()) {
        setError(error, QStringLiteral("Pass either while_shown or until_shown."));
        return false;
    }
    if (answersPrompts && task.isEmpty()) {
        setError(error, QStringLiteral("Pass task with while_shown and until_shown."));
        return false;
    }
    Sign sign = untilShown.isEmpty() ? Sign::disappears(whileShown) : Sign::appears(untilShown);

    std::optional<int> everyMinutes;
    if (!parseMinutes(args, QLatin1StringView("every_minutes"), everyMinutes, error))
        return false;

    QString title;
    if (!parseTitle(args, title, error))
        return false;

    out.plan = WatchPlan{
        windowId,
        argText(args, QLatin1StringView("item")),
        std::move(sign),
        everyMinutes.value_or(1),
        answersPrompts ? whileShown : QString{},
    };
    out.title = std::move(title);
    out.task = task;
    const QJsonValue keepWatching = args.value(QStringLiteral("keep_watching"));
    out.repeats = answersPrompts || (keepWatching.isBool() && keepWatching.toBool());
    if (error)
        error->clear();
    return true;
}

bool Engine::parseSchedule(const QJsonObject &args, const QDateTime &now, ScheduleRequest &out,
                           QString *error, const QTimeZone &zone) {
    const QString task = argText(args, QLatin1StringView("task"));
    if (task.isEmpty()) {
        setError(error, QStringLiteral("Pass task."));
        return false;
    }

    std::optional<int> inMinutes;
    std::optional<int> everyMinutes;
    if (!parseMinutes(args, QLatin1StringView("in_minutes"), inMinutes, error))
        return false;
    if (!parseMinutes(args, QLatin1StringView("every_minutes"), everyMinutes, error))
        return false;
    const QString timeText = argText(args, QLatin1StringView("time"));

    const int provided = (inMinutes.has_value() ? 1 : 0) + (everyMinutes.has_value() ? 1 : 0)
        + (!timeText.isEmpty() ? 1 : 0);
    if (provided != 1) {
        setError(error, QStringLiteral("Pass one of in_minutes, every_minutes or time."));
        return false;
    }

    Schedule schedule;
    if (inMinutes.has_value()) {
        if (!now.isValid()) {
            setError(error, QStringLiteral("That time has already passed."));
            return false;
        }
        schedule = Schedule::once(now.addSecs(qint64(*inMinutes) * 60));
    } else if (everyMinutes.has_value()) {
        schedule = Schedule::every(*everyMinutes);
    } else {
        static const QRegularExpression timePattern(QStringLiteral(R"(\A([0-9]{1,2}):([0-9]{2})\z)"));
        const auto match = timePattern.match(timeText);
        if (!match.hasMatch()) {
            setError(error, QStringLiteral("Pass time as HH:MM in 24-hour time."));
            return false;
        }
        const int hour = match.captured(1).toInt();
        const int minute = match.captured(2).toInt();
        if (hour < 0 || hour >= 24 || minute < 0 || minute >= 60) {
            setError(error, QStringLiteral("Pass time as HH:MM in 24-hour time."));
            return false;
        }

        static const QStringList lowerDays{
            QStringLiteral("sunday"),
            QStringLiteral("monday"),
            QStringLiteral("tuesday"),
            QStringLiteral("wednesday"),
            QStringLiteral("thursday"),
            QStringLiteral("friday"),
            QStringLiteral("saturday"),
        };
        QList<int> weekdays;
        const QJsonValue daysVal = args.value(QStringLiteral("days"));
        if (!daysVal.isUndefined() && !daysVal.isNull()) {
            if (!daysVal.isArray()) {
                setError(error, QStringLiteral("Pass days as names such as monday."));
                return false;
            }
            const QJsonArray arr = daysVal.toArray();
            for (const QJsonValue &entry : arr) {
                if (!entry.isString()) {
                    setError(error, QStringLiteral("Pass days as names such as monday."));
                    return false;
                }
                const qsizetype idx = lowerDays.indexOf(entry.toString().toLower());
                if (idx < 0) {
                    setError(error, QStringLiteral("Pass days as names such as monday."));
                    return false;
                }
                weekdays.append(static_cast<int>(idx + 1));
            }
        }

        const Schedule daily = Schedule::daily(hour, minute, std::move(weekdays));
        const QJsonValue repeatsVal = args.value(QStringLiteral("repeats"));
        if (repeatsVal.isBool() && repeatsVal.toBool()) {
            schedule = daily;
        } else {
            const QDateTime next = daily.next(now, zone);
            schedule = next.isValid() ? Schedule::once(next) : daily;
        }
    }

    QString title;
    if (!parseTitle(args, title, error))
        return false;

    out.schedule = std::move(schedule);
    out.title = std::move(title);
    out.task = task;
    out.repeats = (out.schedule.kind != Schedule::Kind::Once);
    if (error)
        error->clear();
    return true;
}

QList<Monitor> load(const QString &path, QString *error) {
    if (error)
        error->clear();
    if (!QFileInfo::exists(path))
        return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        setError(error, file.errorString());
        return {};
    }
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isArray()) {
        setError(error, parseError.error != QJsonParseError::NoError
                            ? parseError.errorString()
                            : QStringLiteral("Monitor file must contain a JSON array."));
        return {};
    }

    QList<Monitor> result;
    QSet<QString> seenIds;
    const QJsonArray array = doc.array();
    for (const QJsonValue &entry : array) {
        if (!entry.isObject())
            continue;
        Monitor m;
        if (!fromJson(entry.toObject(), m))
            continue;
        if (seenIds.contains(m.id))
            continue;
        seenIds.insert(m.id);
        result.append(std::move(m));
    }
    return result;
}

bool save(const QString &path, const QList<Monitor> &monitors, QString *error) {
    if (!ensureParentDirectory(path)) {
        setError(error, QStringLiteral("Couldn't create monitor folder."));
        return false;
    }

    QJsonArray array;
    for (const Monitor &m : monitors)
        array.append(toJson(m));
    const QByteArray data = QJsonDocument(array).toJson(QJsonDocument::Indented);

    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly)) {
        setError(error, file.errorString());
        return false;
    }
    if (!file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        file.cancelWriting();
        setError(error, file.errorString());
        return false;
    }
    if (file.write(data) != data.size()) {
        file.cancelWriting();
        setError(error, file.errorString());
        return false;
    }
    if (!file.commit()) {
        setError(error, file.errorString());
        return false;
    }
    if (error)
        error->clear();
    return true;
}

}
