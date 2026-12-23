#include "calendar.h"

#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace {

constexpr qint64 kLeadSecs = 60;
constexpr qint64 kExpireAfterStartSecs = 120;
constexpr qint64 kWindowAheadSecs = 75;
constexpr qint64 kMaxFileSize = 16 * 1024 * 1024;
constexpr qint64 kMaxTotalBytes = 64 * 1024 * 1024;
constexpr int kMaxFiles = 500;
constexpr int kMaxDepth = 3;
constexpr int kMaxWatchDirs = 64;
constexpr int kMaxRecurrenceSteps = 50000;
constexpr qint64 kMaxDurationSecs = 366LL * 86400;

bool domainMatches(const QString &host, const QString &name) {
    return host == name || host.endsWith('.' + name);
}

bool pathHasPrefix(const QString &path, const QString &prefix) {
    return path.startsWith(prefix) && path.size() > prefix.size();
}

bool authorityHasUserInfo(const QString &rawUrl) {
    const qsizetype schemeEnd = rawUrl.indexOf(QStringLiteral("://"));
    if (schemeEnd < 0)
        return true;
    const qsizetype start = schemeEnd + 3;
    qsizetype end = rawUrl.size();
    for (const QChar c : {QChar('/'), QChar('?'), QChar('#')}) {
        const qsizetype pos = rawUrl.indexOf(c, start);
        if (pos >= 0 && pos < end)
            end = pos;
    }
    return rawUrl.mid(start, end - start).contains('@');
}

QDateTime wallTime(const QDate &date, const QTime &time, const QTimeZone &tz) {
    if (!date.isValid() || !time.isValid() || !tz.isValid())
        return {};
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
    return QDateTime(date, time, tz, QDateTime::TransitionResolution::Reject);
#else
    const QDateTime dt(date, time, tz);
    if (!dt.isValid() || dt.date() != date || dt.time() != time)
        return {};
    return dt;
#endif
}

QTimeZone resolveIana(const QString &candidate) {
    if (candidate.isEmpty())
        return {};
    const QByteArray id = candidate.toUtf8();
    if (candidate.compare(QStringLiteral("UTC"), Qt::CaseInsensitive) == 0
        || candidate.compare(QStringLiteral("Etc/UTC"), Qt::CaseInsensitive) == 0
        || candidate.compare(QStringLiteral("GMT"), Qt::CaseInsensitive) == 0) {
        return QTimeZone::utc();
    }
    if (QTimeZone::isTimeZoneIdAvailable(id)) {
        const QTimeZone tz(id);
        if (tz.isValid())
            return tz;
    }
    return {};
}

QTimeZone resolveTimeZone(const QString &rawTzid, const QHash<QString, QString> &aliases) {
    const QString tzid = rawTzid.trimmed();
    if (tzid.isEmpty())
        return {};

    if (const auto tz = resolveIana(tzid); tz.isValid())
        return tz;

    if (const auto alias = aliases.value(tzid); !alias.isEmpty()) {
        if (const auto tz = resolveIana(alias); tz.isValid())
            return tz;
    }

    QString stripped = tzid;
    while (stripped.startsWith('/'))
        stripped.remove(0, 1);
    if (const auto tz = resolveIana(stripped); tz.isValid())
        return tz;

    const QStringList parts = stripped.split('/', Qt::SkipEmptyParts);
    for (int take : {3, 2}) {
        if (parts.size() >= take) {
            const QString tail = parts.mid(parts.size() - take).join('/');
            if (const auto tz = resolveIana(tail); tz.isValid())
                return tz;
        }
    }

    const QByteArray iana = QTimeZone::windowsIdToDefaultIanaId(tzid.toUtf8());
    if (!iana.isEmpty()) {
        const QTimeZone tz(iana);
        if (tz.isValid())
            return tz;
    }
    return {};
}

struct ParsedDateTime {
    bool ok = false;
    bool isDateOnly = false;
    bool isUtc = false;
    bool floating = false;
    QDate date;
    QTime time;
    QTimeZone zone;
    QDateTime instant;
};

bool parseDigits(QStringView view, int &out) {
    if (view.isEmpty())
        return false;
    int value = 0;
    for (const QChar c : view) {
        if (c < '0' || c > '9')
            return false;
        value = value * 10 + (c.unicode() - '0');
    }
    out = value;
    return true;
}

ParsedDateTime parseDateTimeValue(const QString &value, const QHash<QString, QString> &params,
                                  const QHash<QString, QString> &tzAliases, const QTimeZone &localZone) {
    ParsedDateTime result;
    const QString v = value.trimmed();
    const QString valueType = params.value(QStringLiteral("VALUE")).toUpper();
    if (!valueType.isEmpty() && valueType != QStringLiteral("DATE") && valueType != QStringLiteral("DATE-TIME"))
        return result;

    if (valueType == QStringLiteral("DATE") || (valueType.isEmpty() && v.size() == 8)) {
        if (v.size() != 8)
            return result;
        int y = 0, m = 0, d = 0;
        if (!parseDigits(QStringView(v).mid(0, 4), y)
            || !parseDigits(QStringView(v).mid(4, 2), m)
            || !parseDigits(QStringView(v).mid(6, 2), d)) {
            return result;
        }
        const QDate date(y, m, d);
        if (!date.isValid())
            return result;
        result.ok = true;
        result.isDateOnly = true;
        result.date = date;
        return result;
    }

    if ((v.size() != 15 && v.size() != 16) || v[8] != 'T')
        return result;
    const bool hasZ = v.size() == 16;
    if (hasZ && v[15] != 'Z')
        return result;

    int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
    if (!parseDigits(QStringView(v).mid(0, 4), y)
        || !parseDigits(QStringView(v).mid(4, 2), mo)
        || !parseDigits(QStringView(v).mid(6, 2), d)
        || !parseDigits(QStringView(v).mid(9, 2), h)
        || !parseDigits(QStringView(v).mid(11, 2), mi)
        || !parseDigits(QStringView(v).mid(13, 2), s)) {
        return result;
    }

    const QDate date(y, mo, d);
    const QTime time(h, mi, s);
    if (!date.isValid() || !time.isValid())
        return result;

    const bool hasTzid = params.contains(QStringLiteral("TZID"));
    if (hasZ && hasTzid)
        return result;

    if (hasZ) {
        result.zone = QTimeZone::utc();
        result.isUtc = true;
        result.instant = QDateTime(date, time, result.zone);
    } else if (hasTzid) {
        result.zone = resolveTimeZone(params.value(QStringLiteral("TZID")), tzAliases);
        if (!result.zone.isValid())
            return result;
        result.instant = wallTime(date, time, result.zone);
    } else {
        result.floating = true;
        result.zone = localZone;
        result.instant = wallTime(date, time, result.zone);
    }

    if (!result.instant.isValid())
        return result;

    result.ok = true;
    result.date = date;
    result.time = time;
    return result;
}

std::optional<qint64> parseDurationSecs(const QString &raw) {
    static const QRegularExpression re(
        QStringLiteral(R"(\A\+?P(?:(\d+)W|(?:(\d+)D)?(?:T(?:(\d+)H)?(?:(\d+)M)?(?:(\d+)S)?)?)\z)"));
    const QString value = raw.trimmed().toUpper();
    const auto match = re.match(value);
    if (!match.hasMatch())
        return std::nullopt;
    bool any = false;
    qint64 total = 0;
    const std::pair<int, qint64> units[] = {
        {1, 7LL * 86400}, {2, 86400LL}, {3, 3600LL}, {4, 60LL}, {5, 1LL}
    };
    for (const auto &[group, mult] : units) {
        const QString cap = match.captured(group);
        if (cap.isEmpty())
            continue;
        any = true;
        bool ok = false;
        const qint64 n = cap.toLongLong(&ok);
        if (!ok || n < 0 || n > kMaxDurationSecs / mult)
            return std::nullopt;
        total += n * mult;
        if (total > kMaxDurationSecs)
            return std::nullopt;
    }
    if (!any || total <= 0)
        return std::nullopt;
    return total;
}

QString unescapeText(const QString &raw) {
    QString out;
    out.reserve(raw.size());
    for (qsizetype i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 1 < raw.size()) {
            const QChar next = raw[++i];
            if (next == 'n' || next == 'N')
                out.append('\n');
            else if (next == ',' || next == ';' || next == '\\')
                out.append(next);
            else {
                out.append('\\');
                out.append(next);
            }
        } else {
            out.append(raw[i]);
        }
    }
    return out;
}

struct ContentLine {
    bool ok = false;
    QString name;
    QHash<QString, QString> params;
    QString value;
};

ContentLine parseContentLine(const QString &line) {
    ContentLine out;
    bool inQuotes = false;
    qsizetype colon = -1;
    for (qsizetype i = 0; i < line.size(); ++i) {
        const QChar c = line[i];
        if (c == '"')
            inQuotes = !inQuotes;
        else if (c == ':' && !inQuotes) {
            colon = i;
            break;
        }
    }
    if (colon <= 0 || inQuotes)
        return out;

    const QString header = line.left(colon);
    out.value = line.mid(colon + 1);

    QStringList parts;
    qsizetype start = 0;
    inQuotes = false;
    for (qsizetype i = 0; i < header.size(); ++i) {
        const QChar c = header[i];
        if (c == '"')
            inQuotes = !inQuotes;
        else if (c == ';' && !inQuotes) {
            parts.append(header.mid(start, i - start));
            start = i + 1;
        }
    }
    if (inQuotes)
        return out;
    parts.append(header.mid(start));

    out.name = parts.first().trimmed().toUpper();
    if (out.name.isEmpty())
        return out;

    for (qsizetype i = 1; i < parts.size(); ++i) {
        const QString &param = parts[i];
        const qsizetype eq = param.indexOf('=');
        if (eq <= 0)
            return ContentLine{};
        const QString key = param.left(eq).trimmed().toUpper();
        QString val = param.mid(eq + 1).trimmed();
        if (val.size() >= 2 && val.startsWith('"') && val.endsWith('"'))
            val = val.mid(1, val.size() - 2);
        out.params.insert(key, val);
    }

    out.ok = true;
    return out;
}

QByteArray unfoldIcs(const QByteArray &raw) {
    qsizetype i = 0;
    if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF
        && static_cast<unsigned char>(raw[1]) == 0xBB && static_cast<unsigned char>(raw[2]) == 0xBF) {
        i = 3;
    }
    QByteArray out;
    out.reserve(raw.size());
    for (; i < raw.size(); ++i) {
        const char c = raw[i];
        if (c == '\r') {
            const bool crlf = (i + 1 < raw.size() && raw[i + 1] == '\n');
            const qsizetype next = crlf ? i + 2 : i + 1;
            if (next < raw.size() && (raw[next] == ' ' || raw[next] == '\t')) {
                i = next;
                continue;
            }
            if (crlf)
                ++i;
            out.append('\n');
        } else if (c == '\n') {
            if (i + 1 < raw.size() && (raw[i + 1] == ' ' || raw[i + 1] == '\t')) {
                ++i;
                continue;
            }
            out.append('\n');
        } else {
            out.append(c);
        }
    }
    return out;
}

int parseWeekday(const QString &code) {
    if (code == QStringLiteral("MO")) return 1;
    if (code == QStringLiteral("TU")) return 2;
    if (code == QStringLiteral("WE")) return 3;
    if (code == QStringLiteral("TH")) return 4;
    if (code == QStringLiteral("FR")) return 5;
    if (code == QStringLiteral("SA")) return 6;
    if (code == QStringLiteral("SU")) return 7;
    return 0;
}

struct ByDayRule {
    int ordinal = 0;
    int dayOfWeek = 0;
};

struct RRule {
    enum class Freq { Daily, Weekly, Monthly, Yearly };
    bool valid = false;
    Freq freq = Freq::Daily;
    int interval = 1;
    int count = 0;
    QDateTime until;
    int wkst = 1;
    QList<ByDayRule> byDay;
    QList<int> byMonthDay;
    QList<int> byMonth;
};

RRule parseRRule(const QString &value, const ParsedDateTime &dtstart, const QTimeZone &localZone) {
    RRule rule;
    bool hasFreq = false;
    bool hasCount = false;
    bool hasUntil = false;
    QSet<QString> seenKeys;

    const QStringList parts = value.trimmed().split(';', Qt::SkipEmptyParts);
    if (parts.isEmpty())
        return rule;

    for (const QString &part : parts) {
        const qsizetype eq = part.indexOf('=');
        if (eq <= 0)
            return RRule{};
        const QString key = part.left(eq).trimmed().toUpper();
        const QString val = part.mid(eq + 1).trimmed().toUpper();
        if (val.isEmpty() || seenKeys.contains(key))
            return RRule{};
        seenKeys.insert(key);

        if (key == QStringLiteral("FREQ")) {
            hasFreq = true;
            if (val == QStringLiteral("DAILY"))
                rule.freq = RRule::Freq::Daily;
            else if (val == QStringLiteral("WEEKLY"))
                rule.freq = RRule::Freq::Weekly;
            else if (val == QStringLiteral("MONTHLY"))
                rule.freq = RRule::Freq::Monthly;
            else if (val == QStringLiteral("YEARLY"))
                rule.freq = RRule::Freq::Yearly;
            else
                return RRule{};
        } else if (key == QStringLiteral("INTERVAL")) {
            bool ok = false;
            const int n = val.toInt(&ok);
            if (!ok || n < 1 || n > 1000)
                return RRule{};
            rule.interval = n;
        } else if (key == QStringLiteral("COUNT")) {
            bool ok = false;
            const int n = val.toInt(&ok);
            if (!ok || n < 1 || n > kMaxRecurrenceSteps)
                return RRule{};
            rule.count = n;
            hasCount = true;
        } else if (key == QStringLiteral("UNTIL")) {
            const auto parsed = parseDateTimeValue(val, {}, {}, localZone);
            if (!parsed.ok || parsed.isDateOnly)
                return RRule{};
            if (dtstart.floating != parsed.floating)
                return RRule{};
            rule.until = parsed.instant.toUTC();
            hasUntil = true;
        } else if (key == QStringLiteral("WKST")) {
            const int dow = parseWeekday(val);
            if (dow == 0)
                return RRule{};
            rule.wkst = dow;
        } else if (key == QStringLiteral("BYDAY")) {
            static const QRegularExpression byDayRe(QStringLiteral(R"(\A([+-]?[1-5])?(MO|TU|WE|TH|FR|SA|SU)\z)"));
            for (const QString &tok : val.split(',')) {
                const auto m = byDayRe.match(tok);
                if (!m.hasMatch())
                    return RRule{};
                ByDayRule item;
                if (!m.captured(1).isEmpty()) {
                    bool ok = false;
                    item.ordinal = m.captured(1).toInt(&ok);
                    if (!ok || item.ordinal == 0)
                        return RRule{};
                }
                item.dayOfWeek = parseWeekday(m.captured(2));
                rule.byDay.append(item);
            }
            if (rule.byDay.isEmpty())
                return RRule{};
        } else if (key == QStringLiteral("BYMONTHDAY")) {
            for (const QString &tok : val.split(',')) {
                bool ok = false;
                const int md = tok.toInt(&ok);
                if (!ok || md == 0 || md < -31 || md > 31)
                    return RRule{};
                rule.byMonthDay.append(md);
            }
            if (rule.byMonthDay.isEmpty())
                return RRule{};
        } else if (key == QStringLiteral("BYMONTH")) {
            for (const QString &tok : val.split(',')) {
                bool ok = false;
                const int mo = tok.toInt(&ok);
                if (!ok || mo < 1 || mo > 12)
                    return RRule{};
                rule.byMonth.append(mo);
            }
            if (rule.byMonth.isEmpty())
                return RRule{};
            std::sort(rule.byMonth.begin(), rule.byMonth.end());
            rule.byMonth.erase(std::unique(rule.byMonth.begin(), rule.byMonth.end()), rule.byMonth.end());
        } else {
            return RRule{};
        }
    }

    if (!hasFreq || (hasCount && hasUntil))
        return RRule{};

    if (!rule.byDay.isEmpty() && !rule.byMonthDay.isEmpty())
        return RRule{};

    if (rule.freq == RRule::Freq::Daily || rule.freq == RRule::Freq::Weekly) {
        if (!rule.byMonthDay.isEmpty() || !rule.byMonth.isEmpty())
            return RRule{};
        for (const auto &item : rule.byDay) {
            if (item.ordinal != 0)
                return RRule{};
        }
    } else if (rule.freq == RRule::Freq::Monthly) {
        if (!rule.byMonth.isEmpty())
            return RRule{};
    } else if (rule.freq == RRule::Freq::Yearly) {
        if (!rule.byDay.isEmpty() && rule.byMonth.isEmpty())
            return RRule{};
    }

    rule.valid = true;
    return rule;
}

QList<QDate> datesInMonth(int year, int month, int defaultDay,
                          const QList<ByDayRule> &byDay, const QList<int> &byMonthDay) {
    QList<QDate> dates;
    const QDate first(year, month, 1);
    if (!first.isValid())
        return dates;
    const int days = first.daysInMonth();

    if (!byDay.isEmpty()) {
        for (const auto &rule : byDay) {
            if (rule.ordinal == 0) {
                for (int d = 1; d <= days; ++d) {
                    const QDate cur(year, month, d);
                    if (cur.dayOfWeek() == rule.dayOfWeek)
                        dates.append(cur);
                }
            } else if (rule.ordinal > 0) {
                const int offset = (rule.dayOfWeek - first.dayOfWeek() + 7) % 7;
                const int day = 1 + offset + (rule.ordinal - 1) * 7;
                if (day <= days)
                    dates.append(QDate(year, month, day));
            } else {
                const QDate last(year, month, days);
                const int offset = (last.dayOfWeek() - rule.dayOfWeek + 7) % 7;
                const int day = days - offset + (rule.ordinal + 1) * 7;
                if (day >= 1)
                    dates.append(QDate(year, month, day));
            }
        }
    } else if (!byMonthDay.isEmpty()) {
        for (const int md : byMonthDay) {
            const int day = md > 0 ? md : (days + 1 + md);
            if (day >= 1 && day <= days)
                dates.append(QDate(year, month, day));
        }
    } else if (defaultDay <= days) {
        dates.append(QDate(year, month, defaultDay));
    }

    std::sort(dates.begin(), dates.end());
    dates.erase(std::unique(dates.begin(), dates.end()), dates.end());
    return dates;
}

struct ParsedEvent {
    bool invalid = false;
    bool cancelled = false;
    QString uid;
    int sequence = 0;

    bool hasRecurrenceId = false;
    qint64 recurrenceIdMs = 0;

    bool hasDtStart = false;
    ParsedDateTime dtStart;
    bool hasDtEnd = false;
    ParsedDateTime dtEnd;
    bool hasDuration = false;
    qint64 durationSecs = 0;

    bool hasRRule = false;
    RRule rrule;
    QSet<qint64> exdates;
    QList<QDateTime> rdates;

    QString summary;
    QString urlProp;
    QStringList conferenceProps;
    QString location;
    QString description;

    QStringList linkFields() const {
        QStringList fields;
        if (!urlProp.isEmpty())
            fields.append(urlProp);
        fields.append(conferenceProps);
        if (!location.isEmpty())
            fields.append(location);
        if (!description.isEmpty())
            fields.append(description);
        return fields;
    }

    qint64 eventDurationSecs() const {
        if (hasDuration)
            return durationSecs;
        if (hasDtEnd && dtStart.ok && dtEnd.ok)
            return dtStart.instant.secsTo(dtEnd.instant);
        return 0;
    }
};

struct ParsedFileData {
    QList<ParsedEvent> events;
    QSet<QString> taintedUids;
};

ParsedFileData parseIcsData(const QByteArray &raw, const QTimeZone &localZone) {
    ParsedFileData fileData;
    if (raw.isEmpty() || raw.contains('\0'))
        return fileData;

    const QByteArray unfolded = unfoldIcs(raw);
    const QList<QByteArray> rawLines = unfolded.split('\n');

    // First pass: collect VTIMEZONE X-LIC-LOCATION aliases before parsing VEVENTs.
    QHash<QString, QString> tzAliases;
    {
        QStringList stack;
        QString currentTzid;
        QString currentLic;
        for (const QByteArray &rawLine : rawLines) {
            if (rawLine.isEmpty())
                continue;
            const auto line = parseContentLine(QString::fromUtf8(rawLine));
            if (!line.ok)
                continue;
            if (line.name == QStringLiteral("BEGIN")) {
                const QString comp = line.value.trimmed().toUpper();
                stack.append(comp);
                if (comp == QStringLiteral("VTIMEZONE")) {
                    currentTzid.clear();
                    currentLic.clear();
                }
            } else if (line.name == QStringLiteral("END")) {
                const QString comp = line.value.trimmed().toUpper();
                if (comp == QStringLiteral("VTIMEZONE") && !currentTzid.isEmpty() && !currentLic.isEmpty())
                    tzAliases.insert(currentTzid, currentLic);
                if (!stack.isEmpty() && stack.last() == comp)
                    stack.removeLast();
            } else if (stack.size() == 2 && stack[0] == QStringLiteral("VCALENDAR")
                       && stack[1] == QStringLiteral("VTIMEZONE")) {
                if (line.name == QStringLiteral("TZID"))
                    currentTzid = line.value.trimmed();
                else if (line.name == QStringLiteral("X-LIC-LOCATION"))
                    currentLic = line.value.trimmed();
            }
        }
    }

    QStringList stack;
    ParsedEvent current;
    bool inEvent = false;
    QString pendingRRule;
    QList<std::pair<QHash<QString, QString>, QString>> pendingExdates;
    QList<std::pair<QHash<QString, QString>, QString>> pendingRdates;

    for (const QByteArray &rawLine : rawLines) {
        if (rawLine.isEmpty())
            continue;
        const auto line = parseContentLine(QString::fromUtf8(rawLine));
        if (!line.ok) {
            if (inEvent && stack.size() == 2)
                current.invalid = true;
            continue;
        }

        if (line.name == QStringLiteral("BEGIN")) {
            const QString comp = line.value.trimmed().toUpper();
            stack.append(comp);
            if (stack.size() == 2 && stack[0] == QStringLiteral("VCALENDAR") && comp == QStringLiteral("VEVENT")) {
                current = ParsedEvent{};
                pendingRRule.clear();
                pendingExdates.clear();
                pendingRdates.clear();
                inEvent = true;
            }
            continue;
        }

        if (line.name == QStringLiteral("END")) {
            const QString comp = line.value.trimmed().toUpper();
            if (inEvent && stack.size() == 2 && comp == QStringLiteral("VEVENT")) {
                if (current.hasDtStart && !current.dtStart.isDateOnly) {
                    if (!pendingRRule.isEmpty()) {
                        if (current.hasRRule) {
                            current.invalid = true;
                        } else {
                            current.hasRRule = true;
                            current.rrule = parseRRule(pendingRRule, current.dtStart, localZone);
                            if (!current.rrule.valid)
                                current.invalid = true;
                        }
                    }
                    for (const auto &[params, val] : pendingExdates) {
                        for (const QString &tok : val.split(',', Qt::KeepEmptyParts)) {
                            const auto parsed = parseDateTimeValue(tok, params, tzAliases, localZone);
                            if (!parsed.ok || parsed.isDateOnly) {
                                current.invalid = true;
                                break;
                            }
                            current.exdates.insert(parsed.instant.toUTC().toMSecsSinceEpoch());
                        }
                    }
                    for (const auto &[params, val] : pendingRdates) {
                        if (params.value(QStringLiteral("VALUE")).toUpper() == QStringLiteral("PERIOD")) {
                            current.invalid = true;
                            break;
                        }
                        for (const QString &tok : val.split(',', Qt::KeepEmptyParts)) {
                            const auto parsed = parseDateTimeValue(tok, params, tzAliases, localZone);
                            if (!parsed.ok || parsed.isDateOnly) {
                                current.invalid = true;
                                break;
                            }
                            current.rdates.append(parsed.instant.toUTC());
                        }
                    }
                }

                if (current.invalid) {
                    if (!current.uid.isEmpty() && (current.hasRecurrenceId || current.hasRRule))
                        fileData.taintedUids.insert(current.uid);
                } else if (current.cancelled && current.hasRecurrenceId && !current.uid.isEmpty()) {
                    fileData.events.append(current);
                } else if (current.hasDtStart && !current.dtStart.isDateOnly) {
                    if (!(current.hasDtEnd && current.hasDuration))
                        fileData.events.append(current);
                    else if (!current.uid.isEmpty())
                        fileData.taintedUids.insert(current.uid);
                }
                inEvent = false;
            }
            if (!stack.isEmpty() && stack.last() == comp)
                stack.removeLast();
            continue;
        }

        // Ignore properties inside nested components like VALARM.
        if (!inEvent || stack.size() != 2)
            continue;

        const QString &name = line.name;
        if (name == QStringLiteral("UID")) {
            current.uid = line.value.trimmed();
        } else if (name == QStringLiteral("SEQUENCE")) {
            bool ok = false;
            const int seq = line.value.trimmed().toInt(&ok);
            if (ok && seq >= 0)
                current.sequence = seq;
        } else if (name == QStringLiteral("STATUS")) {
            if (line.value.trimmed().compare(QStringLiteral("CANCELLED"), Qt::CaseInsensitive) == 0)
                current.cancelled = true;
        } else if (name == QStringLiteral("DTSTART")) {
            if (current.hasDtStart) {
                current.invalid = true;
            } else {
                current.hasDtStart = true;
                current.dtStart = parseDateTimeValue(line.value, line.params, tzAliases, localZone);
                if (!current.dtStart.ok)
                    current.invalid = true;
            }
        } else if (name == QStringLiteral("DTEND")) {
            if (current.hasDtEnd) {
                current.invalid = true;
            } else {
                current.hasDtEnd = true;
                current.dtEnd = parseDateTimeValue(line.value, line.params, tzAliases, localZone);
                if (!current.dtEnd.ok || current.dtEnd.isDateOnly)
                    current.invalid = true;
            }
        } else if (name == QStringLiteral("DURATION")) {
            if (current.hasDuration) {
                current.invalid = true;
            } else {
                current.hasDuration = true;
                const auto secs = parseDurationSecs(line.value);
                if (!secs)
                    current.invalid = true;
                else
                    current.durationSecs = *secs;
            }
        } else if (name == QStringLiteral("RECURRENCE-ID")) {
            if (current.hasRecurrenceId || line.params.contains(QStringLiteral("RANGE"))) {
                current.hasRecurrenceId = true;
                current.invalid = true;
            } else {
                current.hasRecurrenceId = true;
                const auto parsed = parseDateTimeValue(line.value, line.params, tzAliases, localZone);
                if (!parsed.ok || parsed.isDateOnly)
                    current.invalid = true;
                else
                    current.recurrenceIdMs = parsed.instant.toUTC().toMSecsSinceEpoch();
            }
        } else if (name == QStringLiteral("RRULE")) {
            if (!pendingRRule.isEmpty())
                current.invalid = true;
            else
                pendingRRule = line.value;
        } else if (name == QStringLiteral("EXDATE")) {
            pendingExdates.append({line.params, line.value});
        } else if (name == QStringLiteral("RDATE")) {
            pendingRdates.append({line.params, line.value});
        } else if (name == QStringLiteral("SUMMARY")) {
            current.summary = unescapeText(line.value);
        } else if (name == QStringLiteral("URL")) {
            current.urlProp = line.value.trimmed();
        } else if (name == QStringLiteral("CONFERENCE")
                   || name == QStringLiteral("X-GOOGLE-CONFERENCE")
                   || name == QStringLiteral("X-MICROSOFT-SKYPETEAMSMEETINGURL")) {
            current.conferenceProps.append(line.value.trimmed());
        } else if (name == QStringLiteral("LOCATION")) {
            current.location = unescapeText(line.value);
        } else if (name == QStringLiteral("DESCRIPTION")) {
            current.description = unescapeText(line.value);
        }
    }

    return fileData;
}

bool inCandidateWindow(const QDateTime &start, const QDateTime &end, const QDateTime &now) {
    return end > start && end > now && start > now.addSecs(-kExpireAfterStartSecs) && start <= now.addSecs(kWindowAheadSecs);
}

QList<QDateTime> expandRRuleStarts(const ParsedEvent &event, const QDateTime &now) {
    QList<QDateTime> starts;
    const auto &rule = event.rrule;
    if (!rule.valid || !event.dtStart.ok)
        return starts;

    const QDateTime windowStart = now.addSecs(-kExpireAfterStartSecs);
    const QDateTime windowEnd = now.addSecs(kWindowAheadSecs);
    const qint64 durSecs = event.eventDurationSecs();
    if (durSecs <= 0)
        return starts;

    const QTimeZone &tz = event.dtStart.zone;
    const QDate startDate = event.dtStart.date;
    const QTime startTime = event.dtStart.time;
    const QDateTime dtStartUtc = event.dtStart.instant.toUTC();

    if (rule.until.isValid() && rule.until < dtStartUtc)
        return starts;
    if (rule.until.isValid() && rule.until.addSecs(durSecs) < windowStart)
        return starts;

    const qint64 durDays = durSecs / 86400 + 2;
    const QDate targetDate = windowStart.toTimeZone(tz).date().addDays(-durDays);
    const QDate endLimitDate = rule.until.isValid()
        ? std::min(windowEnd.toTimeZone(tz).date().addDays(2), rule.until.toTimeZone(tz).date().addDays(2))
        : windowEnd.toTimeZone(tz).date().addDays(2);

    if (startDate > endLimitDate)
        return starts;

    int produced = 0;
    int steps = 0;
    bool capExceeded = false;
    QDate lastEmittedDate;

    auto acceptDate = [&](const QDate &d) -> bool {
        if (d < startDate)
            return true;
        if (d == lastEmittedDate)
            return true;
        lastEmittedDate = d;

        if (++steps > kMaxRecurrenceSteps) {
            capExceeded = true;
            return false;
        }
        const QDateTime localDt = wallTime(d, startTime, tz);
        if (!localDt.isValid()) {
            // Ambiguous or nonexistent DST wall time: fail closed for this occurrence.
            return true;
        }
        const QDateTime utcStart = localDt.toUTC();
        if (rule.until.isValid() && utcStart > rule.until)
            return false;
        if (rule.count > 0) {
            if (produced >= rule.count)
                return false;
            ++produced;
        }
        if (utcStart > windowEnd)
            return false;
        const QDateTime utcEnd = utcStart.addSecs(durSecs);
        if (inCandidateWindow(utcStart, utcEnd, now))
            starts.append(utcStart);
        return rule.count == 0 || produced < rule.count;
    };

    const bool hasCount = rule.count > 0;
    bool dtStartChecked = false;
    auto ensureDtStart = [&]() -> bool {
        if (dtStartChecked)
            return true;
        dtStartChecked = true;
        return acceptDate(startDate);
    };

    if (rule.freq == RRule::Freq::Daily) {
        QSet<int> allowedDays;
        for (const auto &item : rule.byDay)
            allowedDays.insert(item.dayOfWeek);

        QDate cur = startDate;
        if (!hasCount && targetDate > cur) {
            const qint64 jump = cur.daysTo(targetDate) / rule.interval;
            if (jump > 0) {
                cur = cur.addDays(jump * rule.interval);
                dtStartChecked = true;
            }
        }
        while (cur <= endLimitDate) {
            if (++steps > kMaxRecurrenceSteps) {
                capExceeded = true;
                break;
            }
            if (cur == startDate) {
                if (!ensureDtStart())
                    break;
            } else if (allowedDays.isEmpty() || allowedDays.contains(cur.dayOfWeek())) {
                if (!acceptDate(cur))
                    break;
            }
            cur = cur.addDays(rule.interval);
        }
    } else if (rule.freq == RRule::Freq::Weekly) {
        QSet<int> allowedDays;
        if (rule.byDay.isEmpty()) {
            allowedDays.insert(startDate.dayOfWeek());
        } else {
            for (const auto &item : rule.byDay)
                allowedDays.insert(item.dayOfWeek);
        }

        const int offset = (startDate.dayOfWeek() - rule.wkst + 7) % 7;
        QDate weekStart = startDate.addDays(-offset);
        if (!hasCount && targetDate > weekStart) {
            const qint64 jump = weekStart.daysTo(targetDate) / (7 * rule.interval);
            if (jump > 0) {
                weekStart = weekStart.addDays(jump * 7 * rule.interval);
                dtStartChecked = true;
            }
        }
        bool keepGoing = true;
        while (keepGoing && weekStart <= endLimitDate) {
            if (++steps > kMaxRecurrenceSteps) {
                capExceeded = true;
                break;
            }
            for (int dayOffset = 0; dayOffset < 7; ++dayOffset) {
                const QDate cur = weekStart.addDays(dayOffset);
                if (cur < startDate)
                    continue;
                if (cur > endLimitDate) {
                    keepGoing = false;
                    break;
                }
                if (cur == startDate && !allowedDays.contains(cur.dayOfWeek())) {
                    if (!ensureDtStart()) {
                        keepGoing = false;
                        break;
                    }
                    continue;
                }
                if (allowedDays.contains(cur.dayOfWeek())) {
                    if (cur == startDate)
                        dtStartChecked = true;
                    if (!acceptDate(cur)) {
                        keepGoing = false;
                        break;
                    }
                }
            }
            weekStart = weekStart.addDays(7 * rule.interval);
        }
    } else if (rule.freq == RRule::Freq::Monthly) {
        int totalMonths = startDate.year() * 12 + (startDate.month() - 1);
        const int targetMonths = targetDate.year() * 12 + (targetDate.month() - 1);
        const int endMonths = endLimitDate.year() * 12 + (endLimitDate.month() - 1);
        if (!hasCount && targetMonths > totalMonths) {
            const int jump = (targetMonths - totalMonths) / rule.interval;
            if (jump > 0) {
                totalMonths += jump * rule.interval;
                dtStartChecked = true;
            }
        }
        bool keepGoing = true;
        while (keepGoing && totalMonths <= endMonths) {
            if (++steps > kMaxRecurrenceSteps) {
                capExceeded = true;
                break;
            }
            const int year = totalMonths / 12;
            const int month = (totalMonths % 12) + 1;
            QList<QDate> candidates = datesInMonth(year, month, startDate.day(), rule.byDay, rule.byMonthDay);
            if (!dtStartChecked && year == startDate.year() && month == startDate.month()
                && !candidates.contains(startDate)) {
                candidates.prepend(startDate);
            }
            for (const QDate &cur : candidates) {
                if (cur < startDate)
                    continue;
                if (cur > endLimitDate) {
                    keepGoing = false;
                    break;
                }
                if (cur == startDate)
                    dtStartChecked = true;
                if (!acceptDate(cur)) {
                    keepGoing = false;
                    break;
                }
            }
            totalMonths += rule.interval;
        }
    } else if (rule.freq == RRule::Freq::Yearly) {
        int year = startDate.year();
        if (!hasCount && targetDate.year() > year) {
            const int jump = (targetDate.year() - year) / rule.interval;
            if (jump > 0) {
                year += jump * rule.interval;
                dtStartChecked = true;
            }
        }
        const QList<int> months = rule.byMonth.isEmpty() ? QList<int>{startDate.month()} : rule.byMonth;
        bool keepGoing = true;
        while (keepGoing && year <= endLimitDate.year()) {
            if (++steps > kMaxRecurrenceSteps) {
                capExceeded = true;
                break;
            }
            for (const int month : months) {
                QList<QDate> candidates = datesInMonth(year, month, startDate.day(), rule.byDay, rule.byMonthDay);
                if (!dtStartChecked && year == startDate.year() && month == startDate.month()
                    && !candidates.contains(startDate)) {
                    candidates.prepend(startDate);
                }
                for (const QDate &cur : candidates) {
                    if (cur < startDate)
                        continue;
                    if (cur > endLimitDate) {
                        keepGoing = false;
                        break;
                    }
                    if (cur == startDate)
                        dtStartChecked = true;
                    if (!acceptDate(cur)) {
                        keepGoing = false;
                        break;
                    }
                }
                if (!keepGoing)
                    break;
            }
            year += rule.interval;
        }
    }

    if (capExceeded)
        return {};
    return starts;
}

QList<UpcomingMeeting> expandEvents(const QList<ParsedEvent> &events, const QSet<QString> &taintedUids,
                                    const QDateTime &now) {
    QHash<QString, QHash<qint64, ParsedEvent>> overridesByUid;
    QList<ParsedEvent> standalone;

    for (const auto &event : events) {
        if (!event.uid.isEmpty() && taintedUids.contains(event.uid))
            continue;
        if (event.hasRecurrenceId) {
            if (event.uid.isEmpty())
                continue;
            auto &uidMap = overridesByUid[event.uid];
            auto it = uidMap.find(event.recurrenceIdMs);
            if (it == uidMap.end() || event.sequence >= it->sequence)
                uidMap.insert(event.recurrenceIdMs, event);
        } else {
            standalone.append(event);
        }
    }

    QList<UpcomingMeeting> result;
    auto maybeAdd = [&](const ParsedEvent &ev, const QDateTime &startUtc, const QDateTime &endUtc) {
        if (!inCandidateWindow(startUtc, endUtc, now))
            return;
        if (auto call = Calendar::extractMeeting(ev.summary, startUtc, endUtc, ev.linkFields()))
            result.append(*call);
    };

    for (const auto &uidMap : overridesByUid) {
        for (const auto &ov : uidMap) {
            if (ov.cancelled)
                continue;
            const qint64 dur = ov.eventDurationSecs();
            if (dur <= 0)
                continue;
            const QDateTime startUtc = ov.dtStart.instant.toUTC();
            maybeAdd(ov, startUtc, startUtc.addSecs(dur));
        }
    }

    for (const auto &ev : standalone) {
        if (ev.cancelled)
            continue;
        const qint64 dur = ev.eventDurationSecs();
        if (dur <= 0)
            continue;

        const auto overriddenIt = ev.uid.isEmpty() ? overridesByUid.cend() : overridesByUid.constFind(ev.uid);
        auto isExcluded = [&](qint64 startMs) {
            if (ev.exdates.contains(startMs))
                return true;
            return overriddenIt != overridesByUid.cend() && overriddenIt->contains(startMs);
        };

        if (ev.hasRRule) {
            QSet<qint64> emitted;
            for (const QDateTime &startUtc : expandRRuleStarts(ev, now)) {
                const qint64 startMs = startUtc.toMSecsSinceEpoch();
                if (isExcluded(startMs) || emitted.contains(startMs))
                    continue;
                emitted.insert(startMs);
                maybeAdd(ev, startUtc, startUtc.addSecs(dur));
            }
            for (const QDateTime &rdateUtc : ev.rdates) {
                const qint64 startMs = rdateUtc.toMSecsSinceEpoch();
                if (isExcluded(startMs) || emitted.contains(startMs))
                    continue;
                emitted.insert(startMs);
                maybeAdd(ev, rdateUtc, rdateUtc.addSecs(dur));
            }
        } else {
            const QDateTime startUtc = ev.dtStart.instant.toUTC();
            const qint64 startMs = startUtc.toMSecsSinceEpoch();
            if (!isExcluded(startMs))
                maybeAdd(ev, startUtc, startUtc.addSecs(dur));
            for (const QDateTime &rdateUtc : ev.rdates) {
                const qint64 rStartMs = rdateUtc.toMSecsSinceEpoch();
                if (rStartMs == startMs || isExcluded(rStartMs))
                    continue;
                maybeAdd(ev, rdateUtc, rdateUtc.addSecs(dur));
            }
        }
    }

    return result;
}

void collectIcsInDir(const QDir &dir, int depth, QStringList &files, QStringList &watchDirs) {
    if (depth > kMaxDepth || files.size() >= kMaxFiles)
        return;
    if (watchDirs.size() < kMaxWatchDirs)
        watchDirs.append(dir.absolutePath());

    const auto entries = dir.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Readable,
                                           QDir::Name);
    for (const QFileInfo &info : entries) {
        if (files.size() >= kMaxFiles)
            break;
        if (info.isSymLink() || info.fileName().startsWith('.'))
            continue;
        if (info.isDir()) {
            collectIcsInDir(QDir(info.absoluteFilePath()), depth + 1, files, watchDirs);
        } else if (info.isFile() && info.suffix().compare(QStringLiteral("ics"), Qt::CaseInsensitive) == 0) {
            files.append(info.absoluteFilePath());
        }
    }
}

} // namespace

struct Calendar::Cache {
    struct Entry {
        qint64 modifiedMs = -1;
        qint64 size = -1;
        ParsedFileData parsed;
    };
    QHash<QString, Entry> files;
    QStringList watchDirs;
};

bool UpcomingMeeting::isDue(const QDateTime &now) const {
    if (!start.isValid() || !end.isValid() || end <= start || !now.isValid())
        return false;
    const QDateTime expiry = std::min(end, start.addSecs(kExpireAfterStartSecs));
    return now >= start.addSecs(-kLeadSecs) && now < expiry;
}

std::optional<UpcomingMeeting> MeetingReminders::next(const QList<UpcomingMeeting> &meetings, const QDateTime &now) {
    for (auto it = m_dismissed.begin(); it != m_dismissed.end();) {
        if (it.value() <= now)
            it = m_dismissed.erase(it);
        else
            ++it;
    }

    std::optional<UpcomingMeeting> best;
    for (const auto &meeting : meetings) {
        if (!meeting.isDue(now) || m_dismissed.contains(meeting.id))
            continue;
        if (!best || meeting.start < best->start
            || (meeting.start == best->start && (meeting.title < best->title
                || (meeting.title == best->title && meeting.url.toString() < best->url.toString())))) {
            best = meeting;
        }
    }
    return best;
}

void MeetingReminders::dismiss(const UpcomingMeeting &meeting) {
    m_dismissed.insert(meeting.id, meeting.end);
}

void MeetingReminders::clear() {
    m_dismissed.clear();
}

QString Calendar::providerForUrl(const QUrl &url) {
    if (!url.isValid() || url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0)
        return {};
    if (!url.userInfo().isEmpty() || !url.userName().isEmpty() || !url.password().isEmpty())
        return {};
    if (url.port() != -1 && url.port() != 443)
        return {};

    const QString host = url.host().toLower();
    if (host.isEmpty())
        return {};
    const QString path = url.path().toLower();

    static const QRegularExpression meetCode(QStringLiteral(R"(\A/[a-z]{3}-[a-z]{4}-[a-z]{3}/?\z)"));
    if (host == QStringLiteral("meet.google.com")
        && (meetCode.match(path).hasMatch() || pathHasPrefix(path, QStringLiteral("/lookup/")))) {
        return QStringLiteral("Google Meet");
    }
    if ((domainMatches(host, QStringLiteral("zoom.us")) || domainMatches(host, QStringLiteral("zoomgov.com")))
        && (pathHasPrefix(path, QStringLiteral("/j/")) || pathHasPrefix(path, QStringLiteral("/my/"))
            || pathHasPrefix(path, QStringLiteral("/w/")) || pathHasPrefix(path, QStringLiteral("/s/")))) {
        return QStringLiteral("Zoom");
    }
    if ((domainMatches(host, QStringLiteral("teams.microsoft.com"))
         || domainMatches(host, QStringLiteral("teams.cloud.microsoft"))
         || domainMatches(host, QStringLiteral("teams.live.com")))
        && (pathHasPrefix(path, QStringLiteral("/l/meetup-join/")) || pathHasPrefix(path, QStringLiteral("/meet/")))) {
        return QStringLiteral("Microsoft Teams");
    }
    if (domainMatches(host, QStringLiteral("webex.com"))
        && (pathHasPrefix(path, QStringLiteral("/meet/")) || pathHasPrefix(path, QStringLiteral("/join/"))
            || path.endsWith(QStringLiteral("/j.php")) || path.contains(QStringLiteral("/wbxmjs/joinservice/")))) {
        return QStringLiteral("Webex");
    }
    if (domainMatches(host, QStringLiteral("slack.com")) && pathHasPrefix(path, QStringLiteral("/huddle/")))
        return QStringLiteral("Slack Huddle");
    if (host == QStringLiteral("facetime.apple.com") && path == QStringLiteral("/join"))
        return QStringLiteral("FaceTime");

    return {};
}

std::optional<UpcomingMeeting> Calendar::extractMeeting(const QString &title, const QDateTime &start,
                                                        const QDateTime &end, const QStringList &fields) {
    if (!start.isValid() || !end.isValid() || end <= start)
        return std::nullopt;

    static const QRegularExpression urlRe(QStringLiteral(R"(https://[^\s<>"'()\[\]{}|]+)"),
                                          QRegularExpression::CaseInsensitiveOption);
    static const QString trailingPunct = QStringLiteral(".,;:!?");

    for (const QString &field : fields) {
        if (field.isEmpty())
            continue;
        const QString slice = field.left(16384);
        auto it = urlRe.globalMatch(slice);
        while (it.hasNext()) {
            QString text = it.next().captured(0);
            while (!text.isEmpty() && trailingPunct.contains(text.back()))
                text.chop(1);
            if (text.contains('\\') || authorityHasUserInfo(text))
                continue;
            const QUrl url(text, QUrl::StrictMode);
            const QString provider = providerForUrl(url);
            if (provider.isEmpty())
                continue;

            UpcomingMeeting call;
            call.start = start.toUTC();
            call.end = end.toUTC();
            call.id = {call.start.toMSecsSinceEpoch(), url.host().toLower(), url.path()};
            const QString cleaned = title.simplified().left(200);
            call.title = cleaned.isEmpty() ? tr("Meeting") : cleaned;
            call.url = url;
            call.provider = provider;
            return call;
        }
    }
    return std::nullopt;
}

QList<UpcomingMeeting> Calendar::parseIcs(const QByteArray &data, const QDateTime &now, const QTimeZone &localZone) {
    if (!now.isValid())
        return {};
    const QTimeZone tz = localZone.isValid() ? localZone : QTimeZone::systemTimeZone();
    const auto parsed = parseIcsData(data, tz);
    return expandEvents(parsed.events, parsed.taintedUids, now.toUTC());
}

QString Calendar::expandPath(const QString &path) {
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty() || trimmed.contains(QChar::Null))
        return {};
    const QString expanded = trimmed.startsWith(QStringLiteral("~/"))
        ? QDir::home().filePath(trimmed.mid(2))
        : trimmed;
    if (!QFileInfo(expanded).isAbsolute())
        return {};
    return QDir::cleanPath(expanded);
}

bool Calendar::isValidPath(const QString &path) {
    const QString expanded = expandPath(path);
    if (expanded.isEmpty())
        return false;
    const QFileInfo info(expanded);
    if (!info.exists() || info.isSymLink() || !info.isReadable())
        return false;
    if (info.isFile())
        return info.suffix().compare(QStringLiteral("ics"), Qt::CaseInsensitive) == 0 && info.size() <= kMaxFileSize;
    if (info.isDir())
        return !info.isRoot() && info.canonicalFilePath() != QDir::home().canonicalPath();
    return false;
}

QStringList Calendar::calendarFiles(const QString &path, QString *problem) {
    const QString expanded = expandPath(path);
    if (expanded.isEmpty()) {
        if (problem)
            *problem = tr("Choose a local .ics file or folder.");
        return {};
    }
    const QFileInfo info(expanded);
    if (!info.exists()) {
        if (problem)
            *problem = tr("The selected calendar file or folder could not be found.");
        return {};
    }
    if (info.isSymLink() || !info.isReadable()) {
        if (problem)
            *problem = tr("The selected calendar file or folder cannot be read.");
        return {};
    }
    if (info.isFile()) {
        if (info.suffix().compare(QStringLiteral("ics"), Qt::CaseInsensitive) != 0) {
            if (problem)
                *problem = tr("Choose a local .ics file or folder.");
            return {};
        }
        if (info.size() > kMaxFileSize) {
            if (problem)
                *problem = tr("The selected calendar file is too large.");
            return {};
        }
        return {info.absoluteFilePath()};
    }
    if (!info.isDir() || info.isRoot() || info.canonicalFilePath() == QDir::home().canonicalPath()) {
        if (problem)
            *problem = tr("Choose a local .ics file or folder.");
        return {};
    }
    QStringList files;
    QStringList watchDirs;
    collectIcsInDir(QDir(info.absoluteFilePath()), 0, files, watchDirs);
    files.sort();
    return files;
}

Calendar::Calendar(Settings &settings, Meeting &meeting, QObject *parent)
    : QObject(parent)
    , m_settings(settings)
    , m_meeting(meeting)
    , m_cache(std::make_unique<Cache>()) {
    m_reloadTimer.setSingleShot(true);
    m_reloadTimer.setInterval(150);
    connect(&m_reloadTimer, &QTimer::timeout, this, &Calendar::refresh);

    m_rescanTimer.setInterval(30000);
    connect(&m_rescanTimer, &QTimer::timeout, this, [this] {
        scanFiles(false);
        evaluate();
    });

    m_tickTimer.setInterval(1000);
    connect(&m_tickTimer, &QTimer::timeout, this, &Calendar::evaluate);

    const auto scheduleReload = [this] {
        if (enabled())
            m_reloadTimer.start();
    };
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, scheduleReload);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, scheduleReload);

    connect(&m_settings, &Settings::changed, this, &Calendar::syncConfig);
    connect(&m_meeting, &Meeting::changed, this, &Calendar::syncConfig);
    syncConfig();
}

Calendar::~Calendar() = default;

QString Calendar::startTime() const {
    if (!m_current)
        return {};
    const QTimeZone tz = QTimeZone::systemTimeZone();
    return QLocale().toString(m_current->start.toTimeZone(tz).time(), QLocale::ShortFormat);
}

bool Calendar::validPath(const QString &path) const {
    return isValidPath(path);
}

bool Calendar::enabled() const {
    return m_settings.meetingsEnabled()
        && !m_settings.privateMode()
        && m_settings.meetingReminders()
        && !m_path.isEmpty();
}

void Calendar::setScanProblem(const QString &message) {
    if (m_scanProblem != message) {
        m_scanProblem = message;
        emit changed();
    }
}

void Calendar::setJoinProblem(const QString &message) {
    if (m_joinProblem != message) {
        m_joinProblem = message;
        emit changed();
    }
}

void Calendar::clearCurrent() {
    const bool hadCurrent = m_current.has_value();
    const bool hadJoinProblem = !m_joinProblem.isEmpty();
    m_current.reset();
    m_joinProblem.clear();
    if (hadCurrent || hadJoinProblem)
        emit changed();
}

void Calendar::stopWatching() {
    m_reloadTimer.stop();
    m_rescanTimer.stop();
    m_tickTimer.stop();
    const QStringList paths = m_watcher.files() + m_watcher.directories();
    if (!paths.isEmpty())
        m_watcher.removePaths(paths);
}

void Calendar::watchPath() {
    const QStringList existing = m_watcher.files() + m_watcher.directories();
    if (!existing.isEmpty())
        m_watcher.removePaths(existing);
    if (!enabled())
        return;

    const QString expanded = expandPath(m_path);
    if (expanded.isEmpty())
        return;

    const QFileInfo info(expanded);
    if (info.isSymLink())
        return;

    if (info.isFile()) {
        const QString parentDir = info.absolutePath();
        if (QFileInfo::exists(parentDir))
            m_watcher.addPath(parentDir);
        if (info.exists())
            m_watcher.addPath(info.absoluteFilePath());
    } else if (info.isDir()) {
        QStringList unusedFiles;
        QStringList watchDirs;
        collectIcsInDir(QDir(info.absoluteFilePath()), 0, unusedFiles, watchDirs);
        for (const QString &dirPath : watchDirs)
            m_watcher.addPath(dirPath);
    } else {
        const QString parentDir = info.absolutePath();
        if (QFileInfo::exists(parentDir))
            m_watcher.addPath(parentDir);
    }
}

void Calendar::syncConfig() {
    const QString nextPath = m_settings.data().value(QStringLiteral("calendarPath")).toString().trimmed();
    const bool pathChanged = nextPath != m_path;
    if (pathChanged) {
        m_path = nextPath;
        m_cache->files.clear();
        emit changed();
    }

    if (!enabled()) {
        stopWatching();
        m_cache->files.clear();
        clearCurrent();
        setScanProblem({});
        return;
    }

    if (m_meeting.active()) {
        m_tickTimer.stop();
        clearCurrent();
        return;
    }

    if (pathChanged || !m_rescanTimer.isActive()) {
        watchPath();
        scanFiles(true);
        m_rescanTimer.start();
    }
    if (!m_tickTimer.isActive())
        m_tickTimer.start();
    evaluate();
}

void Calendar::scanFiles(bool force) {
    if (!enabled()) {
        m_cache->files.clear();
        return;
    }

    QString problem;
    const QStringList files = calendarFiles(m_path, &problem);
    if (!problem.isEmpty()) {
        m_cache->files.clear();
        setScanProblem(problem);
        return;
    }

    QSet<QString> currentSet(files.begin(), files.end());
    for (auto it = m_cache->files.begin(); it != m_cache->files.end();) {
        if (!currentSet.contains(it.key()))
            it = m_cache->files.erase(it);
        else
            ++it;
    }

    qint64 totalBytes = 0;
    const QTimeZone tz = QTimeZone::systemTimeZone();
    bool readFailure = false;

    for (const QString &filePath : files) {
        const QFileInfo info(filePath);
        if (info.isSymLink() || !info.isFile() || !info.isReadable())
            continue;
        const qint64 size = info.size();
        if (size > kMaxFileSize || totalBytes + size > kMaxTotalBytes)
            continue;
        totalBytes += size;

        const qint64 modifiedMs = info.lastModified().toMSecsSinceEpoch();
        auto cached = m_cache->files.find(filePath);
        if (!force && cached != m_cache->files.end()
            && cached->modifiedMs == modifiedMs && cached->size == size) {
            continue;
        }

        QFile file(filePath);
        if (!file.open(QIODevice::ReadOnly)) {
            readFailure = true;
            continue;
        }
        const QByteArray bytes = file.read(kMaxFileSize + 1);
        if (bytes.size() > kMaxFileSize)
            continue;

        Cache::Entry entry;
        entry.modifiedMs = modifiedMs;
        entry.size = size;
        entry.parsed = parseIcsData(bytes, tz);
        m_cache->files.insert(filePath, std::move(entry));
    }

    if (readFailure && m_cache->files.isEmpty())
        setScanProblem(tr("The selected calendar file or folder cannot be read."));
    else
        setScanProblem({});
}

void Calendar::refresh() {
    if (!enabled()) {
        clearCurrent();
        return;
    }
    if (m_meeting.active()) {
        clearCurrent();
        return;
    }
    watchPath();
    scanFiles(true);
    evaluate();
}

void Calendar::evaluate() {
    if (!enabled() || m_meeting.active()) {
        clearCurrent();
        return;
    }

    QList<ParsedEvent> allEvents;
    QSet<QString> taintedUids;
    for (const auto &entry : m_cache->files) {
        allEvents.append(entry.parsed.events);
        taintedUids.unite(entry.parsed.taintedUids);
    }

    const QDateTime now = QDateTime::currentDateTimeUtc();
    const QList<UpcomingMeeting> dueCandidates = expandEvents(allEvents, taintedUids, now);
    const std::optional<UpcomingMeeting> next = m_reminders.next(dueCandidates, now);

    const bool isNewReminder = next.has_value() && (!m_current || m_current->id != next->id);
    if (next != m_current) {
        if (!next || (m_current && next->id != m_current->id))
            m_joinProblem.clear();
        m_current = next;
        emit changed();
    }
    if (isNewReminder)
        emit reminderReady();
}

void Calendar::dismiss() {
    if (!m_current)
        return;
    m_reminders.dismiss(*m_current);
    m_current.reset();
    m_joinProblem.clear();
    emit changed();
}

bool Calendar::join(bool record) {
    if (!m_current || !enabled() || m_meeting.active())
        return false;
    const QDateTime now = QDateTime::currentDateTimeUtc();
    if (!m_current->isDue(now)) {
        clearCurrent();
        return false;
    }
    const QUrl target = m_current->url;
    if (providerForUrl(target).isEmpty()) {
        clearCurrent();
        return false;
    }

    if (!QDesktopServices::openUrl(target)) {
        setJoinProblem(tr("Could not open the %1 link.").arg(m_current->provider));
        return false;
    }

    const QString meetingTitle = m_current->title;
    dismiss();
    if (record && !m_meeting.start(meetingTitle))
        emit recordingFailed();
    return true;
}
