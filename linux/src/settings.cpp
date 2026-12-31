#include "settings.h"
#include "ownvoice.h"
#include "storage.h"
#include "knowledge.h"
#include "speech.h"
#include "presets.h"
#include "providers.h"
#include "desktop.h"
#include "vocabulary.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QLockFile>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>
#include <algorithm>
#include <cmath>

QVariantList Settings::presets() const { return Presets::all().toVariantList(); }

namespace {
const QStringList positions{"topLeft", "topCenter", "topRight", "bottomLeft", "bottomCenter", "bottomRight"};

QString configPath() {
    return Settings::folder() + "/config.json";
}

QString expanded(const QString &path) {
    const auto value = path.startsWith("~/") ? QDir::home().filePath(path.mid(2)) : path;
    return QDir::cleanPath(QFileInfo(value).absoluteFilePath());
}

bool readConfig(QJsonObject &result) {
    QFile file(configPath());
    if (!file.exists())
        return true;
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const auto doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject())
        return false;
    result = doc.object();
    if (!result.isEmpty() && !result.contains("setupComplete"))
        result.insert("setupComplete", true);
    return true;
}

bool validPreference(const QJsonValue &original, const QString &key, const QJsonValue &value) {
    if (original.isUndefined())
        return false;
    if (key == "autonomy")
        return value == "supervised" || value == "autonomous";
    if (key == "allowedApps") {
        static const QRegularExpression desktopId(R"(\A[A-Za-z0-9_][A-Za-z0-9_.+@-]*\.desktop\z)");
        if (!value.isArray() || value.toArray().size() > 512)
            return false;
        QSet<QString> seen;
        for (const auto item : value.toArray()) {
            const auto id = item.toString();
            if (id.size() > 255 || !desktopId.match(id).hasMatch() || seen.contains(id)
                || Desktop::protectedWindow({{"class", id}}))
                return false;
            seen.insert(id);
        }
        return true;
    }
    if (original.isNull())
        return value.isNull() || (value.isString() && value.toString().size() <= 255 && !value.toString().contains(QChar::Null));
    return original.type() == value.type();
}

QVariantMap option(const QString &value, const QString &label) {
    return {{"value", value}, {"label", label}};
}

}

QString Settings::hexPath() {
    QJsonObject config;
    return readConfig(config) ? config["hexPath"].toString() : QString{};
}

QString Settings::folder() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/hexpert";
}

Settings::Settings() {
    m_saveFailed = !readConfig(m_config);
    auto *reloadTimer = new QTimer(this);
    reloadTimer->setSingleShot(true);
    connect(reloadTimer, &QTimer::timeout, this, &Settings::reload);
    const auto schedule = [reloadTimer] { reloadTimer->start(60); };
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, schedule);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, schedule);
    watchConfig();
    connect(&m_devices, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        const auto nodes = QJsonDocument::fromJson(m_devices.readAllStandardOutput()).array();
        m_inputs.clear();
        m_inputsRead = !code && status == QProcess::NormalExit;
        if (m_inputsRead) {
            for (const QJsonValue node : nodes) {
                const auto props = node["info"]["props"];
                const auto name = props["node.name"].toString();
                if ((props["media.class"] == "Audio/Source" || props["media.class"] == "Audio/Source/Virtual") && !name.isEmpty()
                    && name != OwnVoice::nodeName)
                    m_inputs.append(option(name, props["node.description"].toString(name)));
            }
        }
        emit inputsChanged();
    });
    connect(&m_catalog, &SpeechCatalog::loaded, this, &Settings::loadModels);
    connect(&m_store, &ModelStore::installed, this, [this](const QString &id) {
        loadModels(m_catalogModels, m_catalogDefault);
        setSpeechModel(id);
    });
    connect(&m_store, &ModelStore::removed, this, [this](const QString &id) {
        loadModels(m_catalogModels, m_catalogDefault);
        if (speechModel() == id)
            setSpeechModel({});
    });
    m_devices.setStandardErrorFile(QProcess::nullDevice());
    auto *timeout = new QTimer(&m_devices);
    timeout->setSingleShot(true);
    connect(&m_devices, &QProcess::started, timeout, [timeout] { timeout->start(5000); });
    connect(&m_devices, &QProcess::finished, timeout, &QTimer::stop);
    connect(timeout, &QTimer::timeout, &m_devices, &QProcess::kill);
}

Settings::~Settings() {
    if (m_devices.state() != QProcess::NotRunning) {
        m_devices.disconnect(this);
        m_devices.kill();
        m_devices.waitForFinished(1000);
    }
}

void Settings::watchConfig() {
    const QFileInfo file(configPath());
    auto dir = file.dir();
    while (!dir.exists() && dir.cdUp()) {}
    if (dir.exists() && !m_watcher.directories().contains(dir.path())) {
        if (!m_watcher.directories().isEmpty())
            m_watcher.removePaths(m_watcher.directories());
        m_watcher.addPath(dir.path());
    }
    if (file.exists() && !m_watcher.files().contains(file.filePath()))
        m_watcher.addPath(file.filePath());
}

void Settings::reload() {
    watchConfig();
    QJsonObject config;
    const bool failed = !readConfig(config);
    if (m_saveFailed == failed && (failed || config == m_config))
        return;
    m_saveFailed = failed;
    if (!failed)
        m_config = config;
    emit changed();
    emit languagesChanged();
}

bool Settings::save(const QJsonObject &changes) {
    if (changes.contains("meetingReminders") && changes.contains("calendarReminders")
        && changes["meetingReminders"] != changes["calendarReminders"])
        return false;
    QJsonObject next;
    const auto path = configPath();
    QLockFile lock(path + ".lock");
    m_saveFailed = !Storage::ensureDirectory(QFileInfo(path).absolutePath()) || !lock.tryLock(100) || !readConfig(next);
    for (auto key : {"agents", "knowledge", "hiddenProviders"}) {
        if (changes.contains(key) && next.value(key) != m_config.value(key))
            m_saveFailed = true;
    }
    if (!m_saveFailed) {
        if (next.isEmpty())
            next.insert("setupComplete", false);
        if (changes.contains("position")) {
            for (const auto *placed : {"launcherCenter", "detachedAt"})
                if (!changes.contains(placed))
                    next.remove(placed);
        }
        for (auto it = changes.constBegin(); it != changes.constEnd(); ++it) {
            if (it.key() == "computerUse" || it.key() == "macIntegrations") {
                if (!valid(it.key(), it.value()))
                    return false;
                auto merged = next[it.key()].toObject();
                const auto patch = it.value().toObject();
                for (auto field = patch.constBegin(); field != patch.constEnd(); ++field)
                    merged.insert(field.key(), field.value());
                next.insert(it.key(), merged);
            } else if (it.key() == "meetingReminders" || it.key() == "calendarReminders") {
                next.insert("meetingReminders", it.value());
                next.insert("calendarReminders", it.value());
            } else if (it.value().isNull() || (it.value().isString() && it.value().toString().isEmpty()))
                next.remove(it.key());
            else
                next.insert(it.key(), it.value());
        }
        m_saveFailed = !Storage::write(path, QJsonDocument(next).toJson());
        lock.unlock();
        if (!m_saveFailed)
            m_config = next;
    }
    watchConfig();
    emit changed();
    emit languagesChanged();
    return !m_saveFailed;
}

QJsonObject Settings::defaults() {
    return {{"privateMode", false}, {"openAtLogin", false}, {"hideFromSharing", true}, {"meetingsEnabled", false}, {"searchMeetings", false},
            {"meetingReminders", false}, {"calendarReminders", false}, {"calendarPath", ""}, {"setupComplete", false},
            {"launcherCenter", QJsonValue::Null}, {"detachedAt", QJsonValue::Null},
            {"computerUse", QJsonObject{{"enabled", false}, {"autonomy", "supervised"}, {"allowedApps", QJsonArray{}},
                {"allowInteraction", true}, {"showCursor", true}, {"model", QJsonValue::Null},
                {"effort", QJsonValue::Null}, {"fastMode", true}}},
            {"macIntegrations", QJsonObject{{"finder", true}, {"spotlight", true}, {"contacts", true},
                {"mail", true}, {"messages", true}, {"shortcuts", true}}},
            {"rememberWork", false}, {"autoSuggest", false}, {"followHexMeetings", false},
            {"routingLog", false}, {"routingAudio", false}, {"annotations", false},
            {"turnOffMicWhenIdle", true}, {"lowerOtherSound", true}, {"continuousListening", true}, {"autoSleepListening", true}, {"autoSleepSeconds", 60},
            {"name", ""}, {"about", ""}, {"facts", ""}, {"instructions", ""}, {"preset", ""},
            {"decisionModelPath", ""}, {"llamaServerPath", ""},
            {"hiddenProviders", QJsonArray{}}, {"vocabulary", QJsonArray{}},
            {"assistant", ""}, {"preferredAssistant", ""}, {"speechModel", ""}, {"speechLanguage", ""},
            {"microphone", ""}, {"position", "topCenter"}, {"allSpaces", true},
            {"talkMode", "toggle"}, {"dictationStyle", "polished"}, {"shortcutsEnabled", false}, {"localRouting", true}};
}

QStringList Settings::choices(const QString &key) {
    if (key == "position")
        return positions;
    if (key == "talkMode")
        return {"hold", "toggle"};
    if (key == "dictationStyle")
        return {"polished", "casual", "notes", "verbatim"};
    return {};
}

bool Settings::valid(const QString &key, const QJsonValue &value) {
    if (Desktop::shortcuts().contains(key))
        return Desktop::validShortcut(value);
    if (const auto options = choices(key); !options.isEmpty())
        return options.contains(value.toString());
    if (key == "decisionModelPath" || key == "llamaServerPath") {
        const auto path = value.toString();
        return value.isString() && !path.contains(QChar::Null) && (path.isEmpty() || QDir::isAbsolutePath(path));
    }
    if (key == "launcherCenter" || key == "detachedAt") {
        if (value.isNull())
            return true;
        const auto validAxis = [](const QJsonValue &axis) {
            return axis.isDouble() && std::isfinite(axis.toDouble()) && std::abs(axis.toDouble()) <= 100000;
        };
        return value.toObject().size() == 2 && validAxis(value["x"]) && validAxis(value["y"]);
    }
    if (key == "autoSleepSeconds")
        return value.toInt() >= 10 && value.toInt() <= 3600;
    if (key == "vocabulary")
        return Vocabulary::validWords(value);
    if (key == "hiddenProviders") {
        auto ids = Providers::builtInIds();
        for (const auto id : value.toArray())
            if (!ids.removeOne(id.toString()))
                return false;
        return value.isArray();
    }
    if (key == "calendarPath" && !value.toString().isEmpty() && !QDir::isAbsolutePath(value.toString()))
        return false;
    const auto original = defaults().value(key);
    if (original.isObject()) {
        const auto patch = value.toObject();
        for (auto it = patch.constBegin(); it != patch.constEnd(); ++it)
            if (!validPreference(original[it.key()], it.key(), it.value()))
                return false;
        return value.isObject();
    }
    return !original.isUndefined() && value.type() == original.type()
        && (!value.isString() || (value.toString().size() <= 32000 && !value.toString().contains(QChar::Null)));
}

QJsonObject Settings::section(const QString &key) const {
    auto result = defaults()[key].toObject();
    const auto saved = m_config.value(key);
    if (saved.isUndefined() && !m_saveFailed)
        return result;
    bool malformed = !saved.isObject();
    for (const auto &field : result.keys()) {
        if (saved[field].isUndefined())
            continue;
        if (validPreference(result[field], field, saved[field]))
            result.insert(field, saved[field]);
        else
            malformed = true;
    }
    if (malformed || m_saveFailed) {
        if (key == "computerUse")
            result.insert("enabled", false);
        else
            for (const auto &field : result.keys())
                result.insert(field, false);
    }
    return result;
}

QVariantMap Settings::values() const {
    auto values = defaults();
    for (const auto &key : values.keys()) {
        if (values[key].isObject())
            values.insert(key, section(key));
        else if (valid(key, m_config.value(key)))
            values.insert(key, m_config.value(key));
    }
    values.insert("meetingReminders", meetingReminders());
    values.insert("calendarReminders", meetingReminders());
    return values.toVariantMap();
}

bool Settings::setValue(const QString &key, const QJsonValue &value) {
    return valid(key, value) && save({{key, value}});
}

QStringList Settings::automaticVocabulary() const {
    return Vocabulary::automaticTerms(m_config["vocabulary"].toArray());
}

void Settings::setSleep(int seconds) {
    if (seconds == 0)
        save({{"autoSleepListening", false}});
    else if (valid("autoSleepSeconds", seconds))
        save({{"autoSleepListening", true}, {"autoSleepSeconds", seconds}});
}

QStringList Settings::localPaths(const QList<QUrl> &urls) const {
    QStringList paths;
    for (const auto &url : urls) {
        if (!url.isLocalFile() || !url.host().isEmpty())
            return {};
        auto path = url.toLocalFile();
        const auto home = QDir::homePath() + '/';
        paths.append(path.startsWith(home) ? "~/" + path.mid(home.size()) : path);
    }
    paths.removeDuplicates();
    return paths;
}

QString Settings::speechProblem() const { return Speech::problem(); }

bool Settings::hexAppInstalled() const {
    return !hexPath().isEmpty() || !QStandardPaths::findExecutable("hex").isEmpty();
}

Knowledge *Settings::knowledge() {
    if (!m_knowledge) {
        m_knowledge = new Knowledge(this);
        auto *notes = new QFileSystemWatcher(m_knowledge);
        connect(notes, &QFileSystemWatcher::directoryChanged, m_knowledge, &Knowledge::reload);
        auto refresh = [this, notes] {
            const auto sources = m_config.value("knowledge").toArray();
            m_knowledge->refresh(sources);
            const auto path = folder() + "/notes";
            const bool included = std::any_of(sources.begin(), sources.end(), [&path](const QJsonValue &source) {
                return source["enabled"].toBool() && expanded(source["path"].toString()) == path;
            });
            if (included && notes->directories().isEmpty() && QFileInfo(path).canonicalFilePath() == path)
                notes->addPath(path);
            else if (!included && !notes->directories().isEmpty())
                notes->removePath(path);
        };
        connect(this, &Settings::changed, m_knowledge, refresh);
        refresh();
    }
    return m_knowledge;
}

bool Settings::updateKnowledge(const QStringList &paths, bool remove) {
    if (paths.isEmpty() || (m_config.contains("knowledge") && !m_config.value("knowledge").isArray()))
        return false;
    auto sources = m_config.value("knowledge").toArray();
    for (const auto &path : paths) {
        const auto file = expanded(path);
        if (path.trimmed().isEmpty() || path.contains(QChar::Null)
            || (!remove && Knowledge::files(file).isEmpty()))
            return false;
        int index = 0;
        while (index < sources.size() && expanded(sources.at(index)["path"].toString()) != file)
            ++index;
        if (remove) {
            if (index < sources.size())
                sources.removeAt(index);
        } else if (index < sources.size()) {
            auto item = sources.at(index).toObject();
            item.insert("enabled", true);
            sources.replace(index, item);
        } else {
            const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            const auto home = QDir::homePath();
            const auto stored = file.startsWith(home + "/") ? "~" + file.mid(home.size()) : file;
            sources.append(QJsonObject{{"id", id}, {"path", stored}, {"enabled", true}});
        }
    }
    return save({{"knowledge", sources}});
}

bool Settings::changeKnowledge(const QString &id, bool enabled, bool remove) {
    auto sources = m_config.value("knowledge").toArray();
    for (int i = 0; i < sources.size(); ++i) {
        auto item = sources.at(i).toObject();
        if (item["id"].toString(item["path"].toString()) != id)
            continue;
        if (remove)
            sources.removeAt(i);
        else {
            item.insert("enabled", enabled);
            sources.replace(i, item);
        }
        return save({{"knowledge", sources}});
    }
    return false;
}

QString Settings::position() const {
    const auto value = m_config.value("position").toString();
    return positions.contains(value) ? value : "topCenter";
}

void Settings::setPosition(const QString &value) {
    if (positions.contains(value))
        save({{"position", value}});
}

void Settings::setMicrophone(const QString &name) {
    save({{"microphone", name}});
}

void Settings::setSpeechModel(const QString &id) {
    QJsonObject changes{{"speechModel", id}};
    if (!m_languages.value(id).contains(speechLanguage()))
        changes.insert("speechLanguage", "");
    save(changes);
}

void Settings::setSpeechLanguage(const QString &language) {
    m_pendingLanguage.clear();
    if (!language.isEmpty() && m_catalogModels.isArray() && !currentModelSupports(language))
        return;
    save({{"speechLanguage", language}});
}

void Settings::refreshSpeech() {
    m_status = "loading";
    emit modelsChanged();
    if (m_devices.state() == QProcess::NotRunning)
        m_devices.start("pw-dump", {"-N"});
    m_catalog.refresh();
}

void Settings::loadModels(const QJsonValue &models, const QString &defaultName) {
    m_catalogModels = models;
    m_catalogDefault = defaultName;
    m_models.clear();
    m_languages.clear();
    m_speechModels.clear();
    m_defaultModel.clear();
    m_defaultModelId.clear();
    const auto installed = m_store.merge(models.toArray());
    QHash<QString, QString> downloadSizes;
    for (const auto &entry : m_store.available())
        if (const auto map = entry.toMap(); !map.value("managed").toBool())
            downloadSizes.insert(map.value("id").toString(), map.value("size").toString());
    QSet<QString> installedIds, seen;
    QJsonArray all = models.toArray();
    for (const QJsonValue model : installed) {
        installedIds.insert(model["id"].toString());
        all.append(model);
    }
    QList<QJsonObject> usable;
    QStringList supported{"en", "pt", "es", "fr", "de", "it", "nl", "pl", "uk", "ru", "ja", "ko", "zh", "hi", "ar"};
    for (const QJsonValue entry : all) {
        const auto model = entry.toObject();
        const auto id = model["id"].toString();
        if (id.isEmpty() || seen.contains(id) || (!installedIds.contains(id) && !downloadSizes.contains(id)))
            continue;
        seen.insert(id);
        usable.append(model);
        for (const QJsonValue value : model["languages"].toArray())
            if (const auto code = value.toString(); !code.isEmpty() && code != "*" && code != "auto" && !supported.contains(code))
                supported.append(code);
    }
    const bool hasDefault = installedIds.contains(ModelStore::defaultId);
    for (const auto &model : usable) {
        const auto id = model["id"].toString();
        const bool isInstalled = installedIds.contains(id);
        auto codes = model["languages"].toVariant().toStringList();
        codes.removeAll(QString{});
        const bool wildcard = codes.removeAll("*") > 0;
        if (wildcard)
            codes.append(supported);
        if (model["supportsLanguageDetection"].toBool() || model["supports_language_detection"].toBool())
            codes.append("auto");
        codes.removeDuplicates();
        const SpeechModelInfo info{id, model["name"].toString(id), downloadSizes.value(id), codes, isInstalled,
            !isInstalled && downloadSizes.contains(id), wildcard};
        m_speechModels.append(info);
        if (!isInstalled)
            continue;
        m_models.append(option(id, info.name));
        m_languages.insert(id, codes);
        if (hasDefault ? id == ModelStore::defaultId
                       : model["selected"].toBool() || (!defaultName.isEmpty() && model["name"] == defaultName)) {
            m_defaultModel = info.name;
            m_defaultModelId = id;
            m_languages.insert("", codes);
        }
    }
    m_status = !m_models.isEmpty() ? "ready" : models.isArray() ? "empty" : "error";
    emit modelsChanged();
    emit languagesChanged();
}

QVariantList Settings::languages() const {
    QStringList codes;
    bool hasAuto = false;
    auto add = [&](const QString &code) {
        if (code == "auto")
            hasAuto = true;
        else if (!code.isEmpty() && !codes.contains(code))
            codes.append(code);
    };
    for (const auto &model : m_speechModels)
        for (const auto &code : model.languages)
            add(code);
    add(speechLanguage());
    QVariantList result;
    for (const auto &code : codes) {
        const auto locale = QLocale(code);
        const auto name = locale.nativeLanguageName();
        result.append(option(code, name.isEmpty() || locale.language() == QLocale::C ? code : name));
    }
    std::sort(result.begin(), result.end(), [](const QVariant &a, const QVariant &b) {
        return a.toMap().value("label").toString().localeAwareCompare(b.toMap().value("label").toString()) < 0;
    });
    if (hasAuto)
        result.prepend(option("auto", "auto"));
    return result;
}

QString Settings::languageInUse() const {
    return speechLanguage().isEmpty() && m_languages.value(modelInUse()).contains("auto") ? "auto" : speechLanguage();
}

bool Settings::currentModelSupports(const QString &language) const {
    if (language.isEmpty())
        return true;
    const auto activeId = modelInUse();
    for (const auto &model : m_speechModels)
        if (!activeId.isEmpty() && model.installed && model.id == activeId)
            return model.supports(language);
    return false;
}

QVariantMap Settings::speechLanguagePlan(const QString &language) const {
    if (language.isEmpty() || currentModelSupports(language))
        return {{"action", "apply"}, {"language", language}};
    for (const auto &model : m_speechModels)
        if (model.installed && model.supports(language))
            return {{"action", "switch"}, {"language", language}, {"modelId", model.id}, {"modelName", model.name}};
    for (const auto &model : m_speechModels)
        if (model.downloadable && model.supports(language))
            return {{"action", "download"}, {"language", language}, {"modelId", model.id}, {"modelName", model.name}, {"size", model.size}};
    return {{"action", "unavailable"}, {"language", language}};
}

bool Settings::applySpeechLanguage(const QString &language, const QString &modelId) {
    if (language.isEmpty() || modelId.isEmpty()) {
        if (!language.isEmpty() && !currentModelSupports(language))
            return false;
        m_pendingLanguage.clear();
        return save({{"speechLanguage", language}});
    }
    for (const auto &model : m_speechModels) {
        if (model.id != modelId || !model.supports(language))
            continue;
        if (model.installed) {
            m_pendingLanguage.clear();
            return save({{"speechModel", model.id}, {"speechLanguage", language}});
        }
        if (!model.downloadable || !m_store.installing().isEmpty())
            return false;
        m_pendingLanguage.clear();
        m_pendingLanguage.model = model.id;
        m_pendingLanguage.language = language;
        m_pendingLanguage.done = connect(&m_store, &ModelStore::installed, this, [this](const QString &id) {
            const auto expectedModel = m_pendingLanguage.model, expectedLang = m_pendingLanguage.language;
            m_pendingLanguage.clear();
            if (id == expectedModel && !expectedLang.isEmpty() && speechModel() == id && currentModelSupports(expectedLang))
                save({{"speechLanguage", expectedLang}});
        });
        m_pendingLanguage.changed = connect(&m_store, &ModelStore::changed, this, [this] {
            if (!m_pendingLanguage.model.isEmpty() && m_store.installing() != m_pendingLanguage.model
                && ModelStore::directory(m_pendingLanguage.model).isEmpty())
                m_pendingLanguage.clear();
        });
        m_store.install(model.id);
        if (m_store.installing() == model.id)
            return true;
        m_pendingLanguage.clear();
        return false;
    }
    return false;
}
