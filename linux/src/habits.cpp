#include "habits.h"
#include "settings.h"
#include "storage.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QRegularExpression>
#include <algorithm>
#include <utility>

namespace {
constexpr int maxHabits = 40;
constexpr int maxCharacters = 200;
constexpr int maxSaidCharacters = 300;
constexpr qint64 maxFileBytes = 256 * 1024;
constexpr int lockTimeoutMs = 500;

QString habitsPath() {
    return Storage::root() + "/habits.json";
}

bool hasForbiddenControl(const QString &text) {
    for (const QChar ch : text) {
        const auto code = ch.unicode();
        if (code == 0 || code == 0x7f || (code < 0x20 && !ch.isSpace()))
            return true;
    }
    return false;
}

QString sanitizeLine(const QString &text) {
    QString cleaned;
    cleaned.reserve(text.size());
    for (const QChar ch : text) {
        const auto code = ch.unicode();
        if (code == 0 || code == 0x7f || (code < 0x20 && !ch.isSpace()))
            continue;
        cleaned.append(ch);
    }
    return cleaned.simplified();
}

bool rootOrFileIsSymlink(const QString &path) {
    return QFileInfo(Storage::root()).isSymLink() || QFileInfo(path).isSymLink();
}
}

Habits::Habits(Settings &settings) : m_settings(settings), m_private(settings.privateMode()) {
    connect(&settings, &Settings::changed, this, &Habits::syncPrivacy);
    if (!m_private)
        refresh();
}

void Habits::syncPrivacy() {
    const bool nowPrivate = m_settings.privateMode();
    if (nowPrivate) {
        const bool hadState = !m_private || !m_entries.isEmpty() || !m_problem.isEmpty();
        m_private = true;
        m_entries.clear();
        m_problem.clear();
        if (hadState)
            emit changed();
        return;
    }
    const bool wasPrivate = m_private;
    m_private = false;
    QList<Entry> entries;
    QString error;
    if (readFile(entries, &error))
        error.clear();
    else
        entries.clear();
    if (wasPrivate || entries != m_entries || error != m_problem) {
        m_entries = std::move(entries);
        m_problem = std::move(error);
        emit changed();
    }
}

QVariantList Habits::items() const {
    if (m_settings.privateMode())
        return {};
    QVariantList result;
    result.reserve(m_entries.size());
    for (auto it = m_entries.crbegin(); it != m_entries.crend(); ++it)
        result.append(QVariantMap{{"id", it->id}, {"text", it->text}, {"said", it->said}, {"at", it->at}});
    return result;
}

QString Habits::problem() const {
    return m_settings.privateMode() ? QString{} : m_problem;
}

QDateTime Habits::changedAt() const {
    const auto path = habitsPath();
    if (rootOrFileIsSymlink(path))
        return {};
    const QFileInfo info(path);
    return info.isFile() ? info.lastModified().toUTC() : QDateTime{};
}

// Matches Mac privacy policy: habits stay shared when Remember Between Sessions is on, including in Private Mode.
QString Habits::primer() const {
    if (!m_settings.data().value("rememberWork").toBool())
        return {};
    QList<Entry> entries;
    if (!readFile(entries) || entries.isEmpty())
        return {};
    QStringList lines;
    lines.reserve(entries.size());
    for (const auto &entry : std::as_const(entries))
        lines.append("- " + entry.id + ": " + sanitizeLine(entry.text));
    return lines.join('\n');
}

bool Habits::namesAddress(const QString &text) {
    static const QRegularExpression pattern(
        R"(@\S+\.|[a-z]+://|[a-z0-9-]\.[a-z]{2,}|\d(?:[\s().-]*\d){8,})",
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    return pattern.match(text).hasMatch();
}

bool Habits::readFile(QList<Entry> &out, QString *error) {
    const auto path = habitsPath();
    const auto fail = [&]() {
        if (error)
            *error = tr("Could not read saved habits.");
        return false;
    };
    if (rootOrFileIsSymlink(path))
        return fail();
    const QFileInfo info(path);
    if (!info.exists()) {
        out.clear();
        return true;
    }
    if (!info.isFile() || info.size() > maxFileBytes)
        return fail();
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return fail();
    const auto bytes = file.read(maxFileBytes + 1);
    if (file.error() != QFile::NoError || bytes.size() > maxFileBytes)
        return fail();
    QJsonParseError parsed;
    const auto doc = QJsonDocument::fromJson(bytes, &parsed);
    if (parsed.error != QJsonParseError::NoError || !doc.isArray())
        return fail();
    QList<Entry> entries;
    for (const QJsonValue item : doc.array()) {
        if (!item.isObject())
            return fail();
        const auto obj = item.toObject();
        const auto idVal = obj.value("id");
        const auto textVal = obj.value("text");
        const auto saidVal = obj.value("said");
        const auto atVal = obj.value("at");
        if (!idVal.isString() || !textVal.isString() || !saidVal.isString() || !atVal.isString())
            return fail();
        const auto id = idVal.toString();
        const auto text = textVal.toString();
        const auto said = saidVal.toString();
        const auto at = atVal.toString();
        if (id.isEmpty() || id.size() > 64 || hasForbiddenControl(id) || id.simplified() != id || id.contains(' ')
            || text.simplified().isEmpty() || hasForbiddenControl(text) || hasForbiddenControl(said)
            || !QDateTime::fromString(at, Qt::ISODate).isValid())
            return fail();
        entries.append({id, text, said, at});
    }
    out = std::move(entries);
    return true;
}

bool Habits::saveFile(const QList<Entry> &entries) {
    const auto path = habitsPath();
    if (rootOrFileIsSymlink(path) || !Storage::ensureDirectory(Storage::root()) || rootOrFileIsSymlink(path))
        return false;
    QJsonArray array;
    for (const auto &entry : entries)
        array.append(QJsonObject{{"at", entry.at}, {"id", entry.id}, {"said", entry.said}, {"text", entry.text}});
    return Storage::write(path, QJsonDocument(array).toJson(QJsonDocument::Indented));
}

void Habits::refresh() {
    if (m_settings.privateMode())
        return;
    QList<Entry> entries;
    QString error;
    if (readFile(entries, &error))
        error.clear();
    else
        entries.clear();
    if (entries != m_entries || error != m_problem) {
        m_entries = std::move(entries);
        m_problem = std::move(error);
        emit changed();
    }
}

QJsonObject Habits::apply(const QString &tool, const QJsonObject &args, const QString &said) {
    if (m_settings.privateMode() || !m_settings.data().value("rememberWork").toBool())
        return {{"error", tr("Habits aren't saved in Private Mode or with Remember Between Sessions off.")}};
    const bool learning = tool == "learn_habit";
    const bool forgetting = tool == "forget_habit";
    if (!learning && !forgetting)
        return {{"error", tr("Unknown habit action.")}};

    QString text;
    QString cleanSaid;
    bool hasForgets = false;
    QString forgets;

    if (learning) {
        for (auto it = args.constBegin(); it != args.constEnd(); ++it)
            if (it.key() != "habit" && it.key() != "replaces")
                return {{"error", tr("Unexpected habit argument.")}};
        const auto habitVal = args.value("habit");
        if (!habitVal.isString() || hasForbiddenControl(habitVal.toString()))
            return {{"error", tr("Write the habit as one sentence of at most %1 characters.").arg(maxCharacters)}};
        text = habitVal.toString().simplified();
        if (text.isEmpty() || text.size() > maxCharacters)
            return {{"error", tr("Write the habit as one sentence of at most %1 characters.").arg(maxCharacters)}};
        if (namesAddress(text))
            return {{"error", tr("A habit can't hold a link, an email address or a long number. Describe it in general words.")}};
        if (args.contains("replaces") && !args.value("replaces").isNull()) {
            if (!args.value("replaces").isString() || hasForbiddenControl(args.value("replaces").toString()))
                return {{"error", tr("Pass the habit ID to replace.")}};
            hasForgets = true;
            forgets = args.value("replaces").toString();
        }
        cleanSaid = sanitizeLine(said).left(maxSaidCharacters);
        if (cleanSaid.isEmpty())
            return {{"error", tr("Habits can only be learned from a user request.")}};
    } else {
        for (auto it = args.constBegin(); it != args.constEnd(); ++it)
            if (it.key() != "id")
                return {{"error", tr("Unexpected habit argument.")}};
        const auto idVal = args.value("id");
        if (!idVal.isString() || idVal.toString().trimmed().isEmpty() || hasForbiddenControl(idVal.toString()))
            return {{"error", tr("Pass id.")}};
        hasForgets = true;
        forgets = idVal.toString();
    }

    const auto path = habitsPath();
    if (rootOrFileIsSymlink(path) || !Storage::ensureDirectory(Storage::root()) || rootOrFileIsSymlink(path))
        return {{"error", tr("Could not save habits.")}};
    QLockFile lock(path + ".lock");
    if (!lock.tryLock(lockTimeoutMs))
        return {{"error", tr("Could not access saved habits.")}};

    QList<Entry> entries;
    QString readError;
    if (!readFile(entries, &readError))
        return {{"error", readError}};

    QString oldId;
    if (hasForgets) {
        const auto match = std::find_if(entries.cbegin(), entries.cend(), [&](const Entry &entry) {
            return entry.id == forgets || entry.text.compare(forgets, Qt::CaseInsensitive) == 0;
        });
        if (match == entries.cend()) {
            QStringList ids;
            for (const auto &entry : std::as_const(entries))
                ids.append(entry.id);
            return {{"error", ids.isEmpty() ? tr("There's no habit %1.").arg(forgets)
                                            : tr("There's no habit %1. Pass its ID: %2.").arg(forgets, ids.join(", "))}};
        }
        oldId = match->id;
    }

    qint64 maxId = 0;
    for (const auto &entry : std::as_const(entries)) {
        bool ok = false;
        const qint64 number = entry.id.size() > 1 ? entry.id.mid(1).toLongLong(&ok) : 0;
        if (ok && number > maxId)
            maxId = number;
    }
    const qint64 next = maxId + 1;

    if (!oldId.isEmpty()) {
        entries.erase(std::remove_if(entries.begin(), entries.end(),
            [&](const Entry &entry) { return entry.id == oldId; }), entries.end());
    }

    if (forgetting) {
        if (!saveFile(entries))
            return {{"error", tr("Could not save habits.")}};
        m_entries = std::move(entries);
        m_problem.clear();
        emit changed();
        return {{"forgotten", true}};
    }

    entries.erase(std::remove_if(entries.begin(), entries.end(),
        [&](const Entry &entry) { return entry.text.compare(text, Qt::CaseInsensitive) == 0; }), entries.end());
    if (entries.size() >= maxHabits)
        return {{"error", tr("There are already %1 habits. Replace one instead.").arg(entries.size())}};

    const Entry learned{QStringLiteral("h%1").arg(next), text, cleanSaid,
        QDateTime::currentDateTimeUtc().toString(Qt::ISODate)};
    entries.append(learned);
    if (!saveFile(entries))
        return {{"error", tr("Could not save habits.")}};
    m_entries = std::move(entries);
    m_problem.clear();
    emit changed();
    return {{"id", learned.id}, {"text", learned.text}};
}

bool Habits::erase(const QString &id) {
    return !id.isEmpty() && eraseMatching(id, tr("Could not erase this habit."));
}

bool Habits::forgetAll() {
    return eraseMatching({}, tr("Could not erase habits."));
}

bool Habits::eraseMatching(const QString &id, const QString &failureMessage) {
    if (m_settings.privateMode())
        return false;
    const auto path = habitsPath();
    if (rootOrFileIsSymlink(path) || !Storage::ensureDirectory(Storage::root()) || rootOrFileIsSymlink(path)) {
        m_problem = failureMessage;
        emit changed();
        return false;
    }
    QLockFile lock(path + ".lock");
    if (!lock.tryLock(lockTimeoutMs)) {
        m_problem = failureMessage;
        emit changed();
        return false;
    }
    QList<Entry> entries;
    QString error;
    if (!readFile(entries, &error)) {
        m_problem = error;
        emit changed();
        return false;
    }
    const auto before = entries.size();
    if (id.isEmpty())
        entries.clear();
    else
        entries.erase(std::remove_if(entries.begin(), entries.end(),
            [&](const Entry &entry) { return entry.id == id; }), entries.end());
    if (entries.size() == before) {
        if (entries != m_entries || !m_problem.isEmpty()) {
            m_entries = std::move(entries);
            m_problem.clear();
            emit changed();
        }
        return false;
    }
    if (!saveFile(entries)) {
        m_problem = failureMessage;
        emit changed();
        return false;
    }
    m_entries = std::move(entries);
    m_problem.clear();
    emit changed();
    emit erased();
    return true;
}
