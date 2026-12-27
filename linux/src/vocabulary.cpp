#include "vocabulary.h"
#include "storage.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <algorithm>

namespace {

constexpr qint64 kMaxJsonBytes = 2 * 1024 * 1024;
constexpr int kMaxLearnedAliases = 200;
constexpr int kMaxEntries = 120;

bool hasControlChars(const QString &text) {
    for (const QChar ch : text) {
        if (ch.isNull() || ch == QLatin1Char('\r') || ch == QLatin1Char('\n'))
            return true;
    }
    return false;
}

bool isSafeModelId(const QString &id) {
    static const QRegularExpression pattern(QStringLiteral(R"(\A[a-zA-Z0-9][a-zA-Z0-9_.-]{0,127}\z)"));
    return pattern.match(id).hasMatch();
}

bool isSafeEngineRoot(const QString &engineDir) {
    const auto root = Storage::root();
    return !QFileInfo(root).isSymLink() && !QFileInfo(engineDir).isSymLink();
}

bool ensureSafeEngineRoot(const QString &engineDir) {
    if (!isSafeEngineRoot(engineDir))
        return false;
    if (!Storage::ensureDirectory(engineDir))
        return false;
    const QFileInfo info(engineDir);
    return info.exists() && info.isDir() && !info.isSymLink();
}

bool readRegularFile(const QString &path, QByteArray &out) {
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile() || info.isSymLink() || info.size() > kMaxJsonBytes)
        return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    out = file.read(kMaxJsonBytes + 1);
    return out.size() <= kMaxJsonBytes;
}

bool isVerifiedManagedModelDir(const QString &engineDir, const QString &modelDir) {
    if (!isSafeEngineRoot(engineDir))
        return false;
    const QFileInfo engineInfo(engineDir);
    const QFileInfo dirInfo(modelDir);
    if (!engineInfo.isDir() || !dirInfo.exists() || !dirInfo.isDir() || dirInfo.isSymLink())
        return false;
    const auto id = dirInfo.fileName();
    if (!isSafeModelId(id))
        return false;
    const auto engineCanon = engineInfo.canonicalFilePath();
    const auto dirCanon = dirInfo.canonicalFilePath();
    if (engineCanon.isEmpty() || dirCanon != engineCanon + QLatin1Char('/') + id)
        return false;

    const auto receiptPath = modelDir + QStringLiteral("/hexpert-model.json");
    QByteArray raw;
    if (!readRegularFile(receiptPath, raw))
        return false;
    const auto doc = QJsonDocument::fromJson(raw);
    return doc.isObject() && doc.object().value(QStringLiteral("id")).toString() == id;
}

QString userHexSettingsPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/hex/settings.json");
}

QJsonArray encodeEntries(const QList<Vocabulary::Entry> &entries) {
    QJsonArray array;
    for (const auto &entry : entries) {
        QJsonArray sounds;
        for (const auto &s : entry.soundsLike)
            sounds.append(s);
        array.append(QJsonObject{
            {QStringLiteral("term"), entry.term},
            {QStringLiteral("sounds_like"), sounds},
        });
    }
    return array;
}

bool writeSettingsObject(const QString &directory, const QJsonArray &vocabulary, const QString &defaultBoost) {
    const auto targetPath = directory + QStringLiteral("/settings.json");
    if (QFileInfo(targetPath).isSymLink())
        return false;

    QJsonObject object;
    QByteArray existingBytes;
    if (readRegularFile(targetPath, existingBytes)) {
        const auto doc = QJsonDocument::fromJson(existingBytes);
        if (doc.isObject())
            object = doc.object();
    }

    object.insert(QStringLiteral("vocabulary"), vocabulary);
    if (!object.contains(QStringLiteral("vocabulary_boost")))
        object.insert(QStringLiteral("vocabulary_boost"), defaultBoost.isEmpty() ? QStringLiteral("normal") : defaultBoost);
    // Speech models that take no vocabulary still get the "sounds like" spellings corrected.
    auto labs = object.value(QStringLiteral("labs")).toObject();
    if (!labs.contains(QStringLiteral("vocabulary_spellings"))) {
        labs.insert(QStringLiteral("vocabulary_spellings"), true);
        object.insert(QStringLiteral("labs"), labs);
    }

    const auto payload = QJsonDocument(object).toJson(QJsonDocument::Compact);
    if (!existingBytes.isEmpty() && existingBytes == payload)
        return true;
    return Storage::write(targetPath, payload);
}

QList<Vocabulary::Entry> ownEntries(const QJsonArray &words) {
    QList<Vocabulary::Entry> entries;
    for (const auto &word : words) {
        QStringList sounds;
        for (const auto &sound : word[QStringLiteral("soundsLike")].toArray())
            sounds.append(sound.toString());
        entries.append({word[QStringLiteral("term")].toString(), sounds});
    }
    return entries;
}

bool isSensitiveWindowTitle(const QString &title) {
    const auto lower = title.toLower();
    static constexpr std::initializer_list<const char *> blocked = {
        "password", "passwort", "passphrase", "passkey", "1password", "bitwarden",
        "keepass", "keychain", "keyring", "proton pass", "protonpass", "proton-pass",
        "lastpass", "dashlane", "nordpass", "enpass", "vaultwarden", "seahorse",
        "kwallet", "pinentry", "polkit", "askpass", "gcr-prompter", "incognito",
        "private browsing", "inprivate",
    };
    for (const auto *needle : blocked) {
        if (lower.contains(QLatin1String(needle)))
            return true;
    }
    return false;
}

const QSet<QString> &commonGenericAppNames() {
    static const QSet<QString> names = {
        QStringLiteral("activity monitor"), QStringLiteral("app store"), QStringLiteral("archive manager"),
        QStringLiteral("audio midi setup"), QStringLiteral("automator"), QStringLiteral("bluetooth"),
        QStringLiteral("bluetooth file exchange"), QStringLiteral("books"), QStringLiteral("calculator"),
        QStringLiteral("calendar"), QStringLiteral("characters"), QStringLiteral("chess"), QStringLiteral("clock"),
        QStringLiteral("colorsync utility"), QStringLiteral("connections"), QStringLiteral("console"),
        QStringLiteral("contacts"), QStringLiteral("dictionary"), QStringLiteral("digital color meter"),
        QStringLiteral("disk usage analyzer"), QStringLiteral("disk utility"), QStringLiteral("disks"),
        QStringLiteral("document scanner"), QStringLiteral("document viewer"), QStringLiteral("extensions"),
        QStringLiteral("facetime"), QStringLiteral("files"), QStringLiteral("find my"), QStringLiteral("finder"),
        QStringLiteral("font book"), QStringLiteral("fonts"), QStringLiteral("freeform"), QStringLiteral("games"),
        QStringLiteral("grapher"), QStringLiteral("help"), QStringLiteral("home"), QStringLiteral("image capture"),
        QStringLiteral("image playground"), QStringLiteral("image viewer"), QStringLiteral("journal"),
        QStringLiteral("keychain access"), QStringLiteral("launchpad"), QStringLiteral("logs"),
        QStringLiteral("mail"), QStringLiteral("maps"), QStringLiteral("messages"),
        QStringLiteral("migration assistant"), QStringLiteral("mission control"), QStringLiteral("music"),
        QStringLiteral("network"), QStringLiteral("news"), QStringLiteral("notes"), QStringLiteral("passwords"),
        QStringLiteral("passwords and keys"), QStringLiteral("phone"), QStringLiteral("photo booth"),
        QStringLiteral("photos"), QStringLiteral("podcasts"), QStringLiteral("power"), QStringLiteral("preview"),
        QStringLiteral("print center"), QStringLiteral("printer"), QStringLiteral("printers"),
        QStringLiteral("quicktime player"), QStringLiteral("reminders"), QStringLiteral("screen reader"),
        QStringLiteral("screenshot"), QStringLiteral("script editor"), QStringLiteral("settings"),
        QStringLiteral("shortcuts"), QStringLiteral("siri"), QStringLiteral("software"), QStringLiteral("sound"),
        QStringLiteral("stickies"), QStringLiteral("stocks"), QStringLiteral("system information"),
        QStringLiteral("system monitor"), QStringLiteral("system settings"), QStringLiteral("terminal"),
        QStringLiteral("text editor"), QStringLiteral("textedit"), QStringLiteral("time machine"),
        QStringLiteral("tips"), QStringLiteral("tour"), QStringLiteral("tv"), QStringLiteral("tweaks"),
        QStringLiteral("users"), QStringLiteral("utilities"), QStringLiteral("videos"),
        QStringLiteral("voice memos"), QStringLiteral("weather"), QStringLiteral("web"), QStringLiteral("welcome"),
    };
    return names;
}

const QSet<QString> &commonWindowTitleWords() {
    static const QSet<QString> words = {
        QStringLiteral("about"), QStringLiteral("account"), QStringLiteral("action"), QStringLiteral("actions"),
        QStringLiteral("active"), QStringLiteral("admin"), QStringLiteral("alert"), QStringLiteral("alerts"),
        QStringLiteral("board"), QStringLiteral("branch"), QStringLiteral("browser"), QStringLiteral("build"),
        QStringLiteral("channel"), QStringLiteral("check"), QStringLiteral("checks"), QStringLiteral("client"),
        QStringLiteral("close"), QStringLiteral("coding"), QStringLiteral("comment"), QStringLiteral("comments"),
        QStringLiteral("config"), QStringLiteral("create"), QStringLiteral("current"), QStringLiteral("dashboard"),
        QStringLiteral("debug"), QStringLiteral("default"), QStringLiteral("design"), QStringLiteral("desktop"),
        QStringLiteral("details"), QStringLiteral("device"), QStringLiteral("devices"), QStringLiteral("direct"),
        QStringLiteral("display"), QStringLiteral("document"), QStringLiteral("documents"),
        QStringLiteral("download"), QStringLiteral("downloads"), QStringLiteral("draft"), QStringLiteral("drafts"),
        QStringLiteral("editor"), QStringLiteral("email"), QStringLiteral("emails"), QStringLiteral("empty"),
        QStringLiteral("error"), QStringLiteral("errors"), QStringLiteral("event"), QStringLiteral("events"),
        QStringLiteral("feature"), QStringLiteral("features"), QStringLiteral("files"), QStringLiteral("filter"),
        QStringLiteral("focus"), QStringLiteral("folder"), QStringLiteral("folders"), QStringLiteral("general"),
        QStringLiteral("guide"), QStringLiteral("history"), QStringLiteral("inbox"), QStringLiteral("index"),
        QStringLiteral("input"), QStringLiteral("install"), QStringLiteral("issue"), QStringLiteral("issues"),
        QStringLiteral("items"), QStringLiteral("launch"), QStringLiteral("latest"), QStringLiteral("library"),
        QStringLiteral("links"), QStringLiteral("lists"), QStringLiteral("little"), QStringLiteral("local"),
        QStringLiteral("login"), QStringLiteral("meeting"), QStringLiteral("meetings"), QStringLiteral("message"),
        QStringLiteral("modal"), QStringLiteral("models"), QStringLiteral("monitor"), QStringLiteral("monthly"),
        QStringLiteral("nightly"), QStringLiteral("notes"), QStringLiteral("notice"), QStringLiteral("online"),
        QStringLiteral("options"), QStringLiteral("order"), QStringLiteral("output"), QStringLiteral("overview"),
        QStringLiteral("pages"), QStringLiteral("panel"), QStringLiteral("patch"), QStringLiteral("people"),
        QStringLiteral("personal"), QStringLiteral("phone"), QStringLiteral("photo"), QStringLiteral("photos"),
        QStringLiteral("plans"), QStringLiteral("player"), QStringLiteral("portal"), QStringLiteral("preview"),
        QStringLiteral("private"), QStringLiteral("profile"), QStringLiteral("project"), QStringLiteral("projects"),
        QStringLiteral("prompt"), QStringLiteral("prompts"), QStringLiteral("public"), QStringLiteral("pull"),
        QStringLiteral("queue"), QStringLiteral("quick"), QStringLiteral("readiness"), QStringLiteral("reading"),
        QStringLiteral("recent"), QStringLiteral("record"), QStringLiteral("release"), QStringLiteral("remote"),
        QStringLiteral("reply"), QStringLiteral("report"), QStringLiteral("reports"), QStringLiteral("request"),
        QStringLiteral("requests"), QStringLiteral("result"), QStringLiteral("results"), QStringLiteral("resume"),
        QStringLiteral("review"), QStringLiteral("reviews"), QStringLiteral("rules"), QStringLiteral("running"),
        QStringLiteral("saved"), QStringLiteral("screen"), QStringLiteral("script"), QStringLiteral("search"),
        QStringLiteral("section"), QStringLiteral("security"), QStringLiteral("select"), QStringLiteral("server"),
        QStringLiteral("session"), QStringLiteral("sessions"), QStringLiteral("setting"), QStringLiteral("share"),
        QStringLiteral("shared"), QStringLiteral("sheet"), QStringLiteral("sheets"), QStringLiteral("shift"),
        QStringLiteral("short"), QStringLiteral("sidebar"), QStringLiteral("signin"), QStringLiteral("signup"),
        QStringLiteral("slide"), QStringLiteral("slides"), QStringLiteral("source"), QStringLiteral("space"),
        QStringLiteral("spaces"), QStringLiteral("speech"), QStringLiteral("stage"), QStringLiteral("start"),
        QStringLiteral("state"), QStringLiteral("status"), QStringLiteral("steps"), QStringLiteral("store"),
        QStringLiteral("stream"), QStringLiteral("studio"), QStringLiteral("style"), QStringLiteral("summary"),
        QStringLiteral("support"), QStringLiteral("switch"), QStringLiteral("system"), QStringLiteral("table"),
        QStringLiteral("tables"), QStringLiteral("target"), QStringLiteral("tasks"), QStringLiteral("teams"),
        QStringLiteral("template"), QStringLiteral("testing"), QStringLiteral("tests"), QStringLiteral("theme"),
        QStringLiteral("thread"), QStringLiteral("threads"), QStringLiteral("ticket"), QStringLiteral("tickets"),
        QStringLiteral("title"), QStringLiteral("today"), QStringLiteral("toggle"), QStringLiteral("tools"),
        QStringLiteral("topic"), QStringLiteral("total"), QStringLiteral("track"), QStringLiteral("untitled"),
        QStringLiteral("update"), QStringLiteral("updates"), QStringLiteral("upload"), QStringLiteral("usage"),
        QStringLiteral("users"), QStringLiteral("value"), QStringLiteral("values"), QStringLiteral("version"),
        QStringLiteral("video"), QStringLiteral("videos"), QStringLiteral("views"), QStringLiteral("voice"),
        QStringLiteral("watch"), QStringLiteral("website"), QStringLiteral("weekly"), QStringLiteral("welcome"),
        QStringLiteral("whiteboard"), QStringLiteral("window"), QStringLiteral("windows"), QStringLiteral("worker"),
        QStringLiteral("workflow"), QStringLiteral("working"), QStringLiteral("workspace"), QStringLiteral("write"),
    };
    return words;
}

bool isTokenChar(QChar ch) {
    // Keep URL, path, email, ticket, and secret-assignment punctuation inside tokens so all-letter filtering rejects them whole.
    return ch.isLetter() || ch.isNumber()
        || ch == QLatin1Char('-') || ch == QLatin1Char('.') || ch == QLatin1Char('@')
        || ch == QLatin1Char('_') || ch == QLatin1Char('/') || ch == QLatin1Char('=');
}

} // namespace

QString Vocabulary::engineDirectory() {
    return Storage::root() + QStringLiteral("/engine");
}

QList<Vocabulary::Alias> Vocabulary::loadAliases() {
    const auto engineDir = engineDirectory();
    if (!isSafeEngineRoot(engineDir))
        return {};
    const auto path = engineDir + QStringLiteral("/learned-aliases.json");
    QByteArray raw;
    if (!readRegularFile(path, raw))
        return {};
    const auto doc = QJsonDocument::fromJson(raw);
    if (!doc.isArray())
        return {};

    QList<Alias> aliases;
    for (const auto &item : doc.array()) {
        if (!item.isObject())
            continue;
        const auto obj = item.toObject();
        const auto spoken = obj.value(QStringLiteral("spoken")).toString().trimmed();
        auto appId = obj.value(QStringLiteral("appID")).toString().trimmed();
        if (appId.isEmpty())
            appId = obj.value(QStringLiteral("appId")).toString().trimmed();
        const auto appName = baseAppName(obj.value(QStringLiteral("appName")).toString());
        if (spoken.size() < 3 || appId.isEmpty() || appName.isEmpty()
            || hasControlChars(spoken) || hasControlChars(appId) || hasControlChars(appName)) {
            continue;
        }
        aliases.append({spoken, appId, appName});
    }
    return aliases;
}

bool Vocabulary::learn(const QString &spoken, const QString &appId, const QString &appName) {
    const auto trimmed = spoken.trimmed();
    const auto id = appId.trimmed();
    const auto base = baseAppName(appName);
    if (trimmed.size() < 3 || trimmed.size() > 128 || id.isEmpty() || id.size() > 255
        || base.isEmpty() || base.size() > 128
        || hasControlChars(trimmed) || hasControlChars(id) || hasControlChars(base)) {
        return false;
    }

    const auto engineDir = engineDirectory();
    if (!ensureSafeEngineRoot(engineDir))
        return false;

    const auto path = engineDir + QStringLiteral("/learned-aliases.json");
    if (QFileInfo(path).isSymLink())
        return false;

    auto existing = loadAliases();
    existing.removeIf([&](const Alias &entry) {
        return entry.spoken.compare(trimmed, Qt::CaseInsensitive) == 0;
    });
    existing.append({trimmed, id, base});
    if (existing.size() > kMaxLearnedAliases)
        existing = existing.mid(existing.size() - kMaxLearnedAliases);

    QJsonArray encoded;
    for (const auto &entry : existing) {
        encoded.append(QJsonObject{
            {QStringLiteral("spoken"), entry.spoken},
            {QStringLiteral("appID"), entry.appId},
            {QStringLiteral("appName"), entry.appName},
        });
    }
    return Storage::write(path, QJsonDocument(encoded).toJson(QJsonDocument::Compact));
}

QList<Vocabulary::Entry> Vocabulary::loadHexVocabulary() {
    const auto path = userHexSettingsPath();
    const QFileInfo fileInfo(path);
    const QFileInfo dirInfo(fileInfo.absolutePath());
    if (dirInfo.isSymLink() || fileInfo.isSymLink())
        return {};

    // Never re-import Hexpert's own managed engine settings as permanent user Hex vocabulary.
    const auto engineCanon = QFileInfo(engineDirectory()).canonicalFilePath();
    const auto hexCanon = fileInfo.canonicalFilePath();
    if (!engineCanon.isEmpty() && !hexCanon.isEmpty()
        && (hexCanon == engineCanon || hexCanon.startsWith(engineCanon + QLatin1Char('/')))) {
        return {};
    }

    QByteArray raw;
    if (!readRegularFile(path, raw))
        return {};
    const auto doc = QJsonDocument::fromJson(raw);
    if (!doc.isObject())
        return {};
    const auto vocabVal = doc.object().value(QStringLiteral("vocabulary"));
    if (!vocabVal.isArray())
        return {};

    QList<Entry> entries;
    for (const auto &item : vocabVal.toArray()) {
        if (item.isString()) {
            const auto plain = item.toString().trimmed();
            if (!plain.isEmpty() && !hasControlChars(plain))
                entries.append({plain, {}});
            continue;
        }
        if (!item.isObject())
            continue;
        const auto obj = item.toObject();
        const auto term = obj.value(QStringLiteral("term")).toString().trimmed();
        if (term.isEmpty() || hasControlChars(term))
            continue;
        QStringList sounds;
        const auto rawSounds = obj.value(QStringLiteral("sounds_like"));
        if (rawSounds.isArray()) {
            for (const auto &s : rawSounds.toArray()) {
                if (!s.isString())
                    continue;
                const auto trimmed = s.toString().trimmed();
                if (!trimmed.isEmpty() && !hasControlChars(trimmed))
                    sounds.append(trimmed);
            }
        }
        entries.append({term, sounds});
    }
    return entries;
}

QString Vocabulary::baseAppName(const QString &name) {
    const auto trimmed = name.trimmed();
    const auto open = trimmed.lastIndexOf(QLatin1Char('('));
    if (open < 0 || !trimmed.endsWith(QLatin1Char(')')))
        return trimmed;
    const auto suffix = trimmed.mid(open + 1, trimmed.size() - open - 2).trimmed().toLower();
    static const QSet<QString> channels = {
        QStringLiteral("nightly"), QStringLiteral("alpha"), QStringLiteral("beta"),
        QStringLiteral("dev"), QStringLiteral("canary"), QStringLiteral("preview"),
        QStringLiteral("insider"), QStringLiteral("insiders"), QStringLiteral("next"),
    };
    if (channels.contains(suffix)) {
        const auto head = trimmed.left(open).trimmed();
        if (!head.isEmpty())
            return head;
    }
    return trimmed;
}

bool Vocabulary::shouldIncludeAppTerm(const QString &baseName) {
    const auto trimmed = baseName.trimmed();
    if (trimmed.size() < 3 || trimmed.size() > 48)
        return false;
    const auto lower = trimmed.toLower();
    if (commonGenericAppNames().contains(lower))
        return false;
    if (lower.contains(QStringLiteral(" helper")) || lower.endsWith(QStringLiteral("agent"))
        || lower.endsWith(QStringLiteral("updater")) || lower.endsWith(QStringLiteral("daemon"))
        || lower.endsWith(QStringLiteral("authwarn")) || lower.endsWith(QStringLiteral("xpc"))) {
        return false;
    }
    return true;
}

QStringList Vocabulary::extractWindowTerms(const QStringList &titles, int maxTerms) {
    if (maxTerms <= 0)
        return {};
    QStringList result;
    QSet<QString> seen;

    for (const auto &rawTitle : titles) {
        const auto trimmed = rawTitle.trimmed();
        if (trimmed.isEmpty() || isSensitiveWindowTitle(trimmed))
            continue;

        qsizetype i = 0;
        const qsizetype n = trimmed.size();
        while (i < n) {
            while (i < n && !isTokenChar(trimmed.at(i)))
                ++i;
            const qsizetype start = i;
            while (i < n && isTokenChar(trimmed.at(i)))
                ++i;
            const qsizetype len = i - start;
            if (len < 5 || len > 24)
                continue;

            const auto token = trimmed.mid(start, len);
            if (!token.at(0).isUpper())
                continue;
            bool allLetters = true;
            bool hasLower = false;
            for (qsizetype k = 0; k < token.size(); ++k) {
                const QChar ch = token.at(k);
                if (!ch.isLetter()) {
                    allLetters = false;
                    break;
                }
                if (k > 0 && ch.isLower())
                    hasLower = true;
            }
            if (!allLetters || !hasLower)
                continue;

            const auto lower = token.toLower();
            if (commonGenericAppNames().contains(lower) || commonWindowTitleWords().contains(lower))
                continue;
            if (!seen.contains(lower)) {
                seen.insert(lower);
                result.append(token);
                if (result.size() >= maxTerms)
                    return result;
            }
        }
    }
    return result;
}

QList<Vocabulary::Entry> Vocabulary::merge(const QList<Alias> &learned,
                                           const QList<Entry> &hexEntries,
                                           const QJsonArray &apps,
                                           const QStringList &windowTerms,
                                           int maxEntries,
                                           const QList<Entry> &own) {
    if (maxEntries <= 0)
        return {};
    QList<Entry> result;
    QHash<QString, int> indexByTerm;

    auto upsert = [&](const QString &rawTerm, const QStringList &soundsLike) {
        const auto term = rawTerm.trimmed();
        if (term.isEmpty())
            return;
        const auto key = term.toLower();
        QStringList cleanSounds;
        for (const auto &raw : soundsLike) {
            const auto trimmed = raw.trimmed();
            if (!trimmed.isEmpty() && trimmed.compare(term, Qt::CaseInsensitive) != 0)
                cleanSounds.append(trimmed);
        }
        const auto it = indexByTerm.constFind(key);
        if (it != indexByTerm.cend()) {
            auto &target = result[it.value()].soundsLike;
            QSet<QString> seen;
            for (const auto &existing : target)
                seen.insert(existing.toLower());
            for (const auto &s : cleanSounds) {
                const auto sKey = s.toLower();
                if (!seen.contains(sKey)) {
                    seen.insert(sKey);
                    target.append(s);
                }
            }
            return;
        }
        if (result.size() >= maxEntries)
            return;
        QStringList deduped;
        QSet<QString> seen;
        for (const auto &s : cleanSounds) {
            const auto sKey = s.toLower();
            if (!seen.contains(sKey)) {
                seen.insert(sKey);
                deduped.append(s);
            }
        }
        indexByTerm.insert(key, static_cast<int>(result.size()));
        result.append({term, deduped});
    };

    // 1. The user's own words, then auto-learned pronunciation aliases.
    for (const auto &entry : own)
        upsert(entry.term, entry.soundsLike);
    for (const auto &alias : learned)
        upsert(baseAppName(alias.appName), {alias.spoken});

    // 2. Existing user vocabulary from Hex (read-only import).
    for (const auto &entry : hexEntries)
        upsert(entry.term, entry.soundsLike);

    auto upsertApps = [&](bool wantRunning) {
        for (const auto &item : apps) {
            if (!item.isObject())
                continue;
            const auto obj = item.toObject();
            const bool running = obj.value(QStringLiteral("running")).toBool();
            if (running != wantRunning)
                continue;
            const auto id = obj.value(QStringLiteral("id")).toString();
            const bool background = obj.value(QStringLiteral("background")).toBool();
            if (background && id.startsWith(QStringLiteral("com.apple.")))
                continue;
            const auto base = baseAppName(obj.value(QStringLiteral("name")).toString());
            if (shouldIncludeAppTerm(base))
                upsert(base, {});
        }
    };

    // 3. Running apps first, then distinctive open window terms, then non-running installed apps.
    upsertApps(true);
    for (const auto &term : windowTerms) {
        if (shouldIncludeAppTerm(term))
            upsert(term, {});
    }
    upsertApps(false);
    return result;
}

QJsonArray Vocabulary::attachAliases(const QList<Alias> &aliases, const QJsonArray &apps) {
    if (aliases.isEmpty() || apps.isEmpty())
        return apps;

    QSet<QString> presentIds;
    QHash<QString, int> baseNameCounts;
    for (const auto &item : apps) {
        if (!item.isObject())
            continue;
        const auto obj = item.toObject();
        const auto id = obj.value(QStringLiteral("id")).toString();
        if (!id.isEmpty())
            presentIds.insert(id);
        const auto baseKey = baseAppName(obj.value(QStringLiteral("name")).toString()).toLower();
        if (!baseKey.isEmpty())
            baseNameCounts[baseKey] += 1;
    }

    QHash<QString, QStringList> byId;
    QHash<QString, QStringList> byUniqueBaseName;
    for (const auto &alias : aliases) {
        if (presentIds.contains(alias.appId)) {
            byId[alias.appId].append(alias.spoken);
        } else {
            const auto baseKey = baseAppName(alias.appName).toLower();
            if (!baseKey.isEmpty() && baseNameCounts.value(baseKey) == 1)
                byUniqueBaseName[baseKey].append(alias.spoken);
        }
    }

    QJsonArray out;
    for (const auto &item : apps) {
        if (!item.isObject()) {
            out.append(item);
            continue;
        }
        auto obj = item.toObject();
        const auto id = obj.value(QStringLiteral("id")).toString();
        const auto baseKey = baseAppName(obj.value(QStringLiteral("name")).toString()).toLower();

        QJsonArray combined;
        QSet<QString> seen;
        const auto existingVal = obj.value(QStringLiteral("aliases"));
        if (existingVal.isArray()) {
            for (const auto &entry : existingVal.toArray()) {
                if (!entry.isString())
                    continue;
                const auto s = entry.toString();
                if (!s.isEmpty() && !seen.contains(s.toLower())) {
                    seen.insert(s.toLower());
                    combined.append(s);
                }
            }
        }

        const auto initialCount = combined.size();
        const auto extra = byId.value(id) + byUniqueBaseName.value(baseKey);
        for (const auto &spoken : extra) {
            const auto key = spoken.toLower();
            if (!spoken.isEmpty() && !seen.contains(key)) {
                seen.insert(key);
                combined.append(spoken);
            }
        }

        if (combined.size() != initialCount)
            obj.insert(QStringLiteral("aliases"), combined);
        out.append(obj);
    }
    return out;
}

QJsonArray Vocabulary::attach(const QJsonArray &apps) {
    return attachAliases(loadAliases(), apps);
}

bool Vocabulary::validWords(const QJsonValue &words) {
    const auto usable = [](const QJsonValue &text) {
        const auto value = text.toString();
        return !value.trimmed().isEmpty() && value.size() <= 128 && !hasControlChars(value);
    };
    const auto list = words.toArray();
    return words.isArray() && std::all_of(list.begin(), list.end(), [&](const QJsonValue &word) {
        const auto sounds = word[QStringLiteral("soundsLike")];
        const auto spellings = sounds.toArray();
        return usable(word[QStringLiteral("term")]) && (sounds.isUndefined() || sounds.isArray())
            && std::all_of(spellings.begin(), spellings.end(), usable);
    });
}

QStringList Vocabulary::automaticTerms(const QJsonArray &own) {
    QByteArray raw;
    if (!readRegularFile(engineDirectory() + QStringLiteral("/settings.json"), raw))
        return {};
    QSet<QString> listed;
    for (const auto &entry : ownEntries(own))
        listed.insert(entry.term.trimmed().toLower());
    QStringList terms;
    for (const auto &entry : QJsonDocument::fromJson(raw)[QStringLiteral("vocabulary")].toArray()) {
        const auto term = entry[QStringLiteral("term")].toString();
        if (!listed.contains(term.toLower()))
            terms.append(term);
    }
    return terms;
}

bool Vocabulary::sync(const QJsonArray &apps, const QStringList &windowTitles, const QJsonArray &own) {
    const auto engineDir = engineDirectory();
    if (!ensureSafeEngineRoot(engineDir))
        return false;

    const auto learned = loadAliases();
    const auto hexEntries = loadHexVocabulary();
    const auto windowTerms = extractWindowTerms(windowTitles);
    const auto merged = merge(learned, hexEntries, apps, windowTerms, kMaxEntries, ownEntries(own));
    const auto encoded = encodeEntries(merged);

    if (!writeSettingsObject(engineDir, encoded, QStringLiteral("normal")))
        return false;

    bool allOk = true;
    for (const auto &id : QDir(engineDir).entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
        const auto modelDir = engineDir + QLatin1Char('/') + id;
        if (!isVerifiedManagedModelDir(engineDir, modelDir))
            continue;
        if (!writeSettingsObject(modelDir, encoded, QStringLiteral("normal")))
            allOk = false;
    }
    return allOk;
}

bool Vocabulary::syncModelDirectory(const QString &modelDirectory) {
    const auto engineDir = engineDirectory();
    if (!isVerifiedManagedModelDir(engineDir, modelDirectory))
        return false;

    QByteArray raw;
    if (!readRegularFile(engineDir + QStringLiteral("/settings.json"), raw))
        return true;
    const auto doc = QJsonDocument::fromJson(raw);
    if (!doc.isObject())
        return false;
    const auto root = doc.object();
    const auto vocab = root.value(QStringLiteral("vocabulary"));
    if (!vocab.isArray())
        return false;
    const auto boost = root.value(QStringLiteral("vocabulary_boost")).toString(QStringLiteral("normal"));
    return writeSettingsObject(modelDirectory, vocab.toArray(), boost);
}

QByteArray Vocabulary::settingsStamp(const QString &directory) {
    if (directory.isEmpty() || QFileInfo(directory).isSymLink())
        return {};
    QByteArray raw;
    if (!readRegularFile(directory + QStringLiteral("/settings.json"), raw))
        return {};
    return QCryptographicHash::hash(raw, QCryptographicHash::Sha256);
}
