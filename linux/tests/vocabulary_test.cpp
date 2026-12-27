#include "apps.h"
#include "hexservice.h"
#include "modelstore.h"
#include "settings.h"
#include "speech.h"
#include "storage.h"
#include "vocabulary.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <memory>

namespace {

bool writeFile(const QString &path, const QByteArray &contents) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(contents) == contents.size();
}

bool writeScript(const QString &path, const QByteArray &body) {
    return writeFile(path, "#!/bin/sh\n" + body + "\n")
        && QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
}

QByteArray readBytes(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.readAll();
}

QJsonDocument readJson(const QString &path) {
    return QJsonDocument::fromJson(readBytes(path));
}

QJsonObject appObj(const QString &id, const QString &name, bool running = false, bool background = false,
                   const QStringList &aliases = {}) {
    QJsonObject obj{
        {QStringLiteral("id"), id},
        {QStringLiteral("name"), name},
        {QStringLiteral("running"), running},
    };
    if (background)
        obj.insert(QStringLiteral("background"), true);
    if (!aliases.isEmpty()) {
        QJsonArray arr;
        for (const auto &a : aliases)
            arr.append(a);
        obj.insert(QStringLiteral("aliases"), arr);
    }
    return obj;
}

QJsonObject findApp(const QJsonArray &apps, const QString &id) {
    for (const auto &item : apps) {
        const auto obj = item.toObject();
        if (obj.value(QStringLiteral("id")).toString() == id)
            return obj;
    }
    return {};
}

QStringList stringList(const QJsonArray &array) {
    QStringList out;
    for (const auto &v : array)
        out.append(v.toString());
    return out;
}

} // namespace

class VocabularyTest : public QObject {
    Q_OBJECT

private:
    std::unique_ptr<QTemporaryDir> m_envDir;

    void resetIsolatedEnv() {
        m_envDir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_envDir->isValid());
        const auto home = m_envDir->path();
        const auto data = home + QStringLiteral("/data");
        const auto config = home + QStringLiteral("/config");
        const auto cache = home + QStringLiteral("/cache");
        const auto runtime = home + QStringLiteral("/run");
        QVERIFY(QDir().mkpath(data));
        QVERIFY(QDir().mkpath(config));
        QVERIFY(QDir().mkpath(cache));
        QVERIFY(QDir().mkpath(runtime));
        qputenv("HOME", home.toUtf8());
        qputenv("XDG_DATA_HOME", data.toUtf8());
        qputenv("XDG_DATA_DIRS", data.toUtf8());
        qputenv("XDG_CONFIG_HOME", config.toUtf8());
        qputenv("XDG_CACHE_HOME", cache.toUtf8());
        qputenv("XDG_RUNTIME_DIR", runtime.toUtf8());
        qunsetenv("HEX_APPLICATION_SUPPORT_DIR");
        qunsetenv("HYPRLAND_INSTANCE_SIGNATURE");
        qunsetenv("DBUS_SESSION_BUS_ADDRESS");
        qputenv("PATH", "");
    }

private slots:
    void init() {
        resetIsolatedEnv();
    }

    void learnPersistsCanonicalJsonDeduplicatesAndCaps() {
        // Invalid entries are rejected cleanly without creating files.
        QVERIFY(!Vocabulary::learn(QStringLiteral("ab"), QStringLiteral("com.purpose.os"), QStringLiteral("Purpose OS")));
        QVERIFY(!Vocabulary::learn(QStringLiteral("   a  "), QStringLiteral("com.purpose.os"), QStringLiteral("Purpose OS")));
        QVERIFY(!Vocabulary::learn(QStringLiteral("purple s"), QString{}, QStringLiteral("Purpose OS")));
        QVERIFY(!Vocabulary::learn(QStringLiteral("purple s"), QStringLiteral("com.purpose.os"), QStringLiteral("   ")));
        QVERIFY(!Vocabulary::learn(QStringLiteral("purple\ns"), QStringLiteral("com.purpose.os"), QStringLiteral("Purpose OS")));
        QVERIFY(!QFileInfo::exists(Vocabulary::engineDirectory() + QStringLiteral("/learned-aliases.json")));

        QVERIFY(Vocabulary::learn(QStringLiteral("  purple s  "), QStringLiteral("com.purpose.os"),
                                  QStringLiteral("Purpose OS (Nightly)")));

        const auto aliasesPath = Vocabulary::engineDirectory() + QStringLiteral("/learned-aliases.json");
        const QFileInfo info(aliasesPath);
        QVERIFY(info.exists());
        QCOMPARE(info.permissions() & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ReadOther | QFileDevice::WriteOther),
                 QFileDevice::Permissions{});

        // Verify exact canonical Mac keys: spoken, appID, appName.
        const auto doc = readJson(aliasesPath);
        QVERIFY(doc.isArray());
        QCOMPARE(doc.array().size(), 1);
        const auto first = doc.array().at(0).toObject();
        QCOMPARE(first.keys().size(), 3);
        QCOMPARE(first.value(QStringLiteral("spoken")).toString(), QStringLiteral("purple s"));
        QCOMPARE(first.value(QStringLiteral("appID")).toString(), QStringLiteral("com.purpose.os"));
        QCOMPARE(first.value(QStringLiteral("appName")).toString(), QStringLiteral("Purpose OS"));

        // Case-insensitive deduplication replaces existing entry for same spoken phrase.
        QVERIFY(Vocabulary::learn(QStringLiteral("excala"), QStringLiteral("com.excalidraw.stable"),
                                  QStringLiteral("Excalidraw")));
        QVERIFY(Vocabulary::learn(QStringLiteral("Purple S"), QStringLiteral("com.purpose.stable"),
                                  QStringLiteral("Purpose OS (Beta)")));
        const auto loaded = Vocabulary::loadAliases();
        QCOMPARE(loaded.size(), 2);
        QCOMPARE(loaded.at(0), (Vocabulary::Alias{QStringLiteral("excala"), QStringLiteral("com.excalidraw.stable"),
                                                  QStringLiteral("Excalidraw")}));
        QCOMPARE(loaded.at(1), (Vocabulary::Alias{QStringLiteral("Purple S"), QStringLiteral("com.purpose.stable"),
                                                  QStringLiteral("Purpose OS")}));

        // 200-entry rolling cap retains the newest 200 aliases.
        for (int i = 0; i < 205; ++i) {
            QVERIFY(Vocabulary::learn(QStringLiteral("alias-%1").arg(i, 3, 10, QLatin1Char('0')),
                                      QStringLiteral("app.%1.desktop").arg(i),
                                      QStringLiteral("App %1").arg(i)));
        }
        const auto capped = Vocabulary::loadAliases();
        QCOMPARE(capped.size(), 200);
        QCOMPARE(capped.first().spoken, QStringLiteral("alias-005"));
        QCOMPARE(capped.last().spoken, QStringLiteral("alias-204"));

        // Symlink at learned-aliases.json is refused without touching the target.
        const auto outside = m_envDir->path() + QStringLiteral("/outside-aliases.json");
        QVERIFY(writeFile(outside, R"({"untouched":true})"));
        QVERIFY(QFile::remove(aliasesPath));
        QVERIFY(QFile::link(outside, aliasesPath));
        QVERIFY(Vocabulary::loadAliases().isEmpty());
        QVERIFY(!Vocabulary::learn(QStringLiteral("blocked"), QStringLiteral("a.desktop"), QStringLiteral("Alpha")));
        QCOMPARE(readBytes(outside), QByteArray(R"({"untouched":true})"));
    }

    void attachPreservesRustContractAndChannelDisambiguation() {
        QVERIFY(Vocabulary::learn(QStringLiteral("purple s"), QStringLiteral("com.purpose.os"),
                                  QStringLiteral("Purpose OS (Nightly)")));
        QVERIFY(Vocabulary::learn(QStringLiteral("excala"), QStringLiteral("com.excalidraw.stable"),
                                  QStringLiteral("Excalidraw")));

        const QJsonArray apps{
            appObj(QStringLiteral("com.purpose.os"), QStringLiteral("Purpose OS (Nightly)"), true),
            appObj(QStringLiteral("com.excalidraw.stable"), QStringLiteral("Excalidraw"), false),
            appObj(QStringLiteral("com.excalidraw.nightly"), QStringLiteral("Excalidraw (Nightly)"), true),
            appObj(QStringLiteral("org.example.mail"), QStringLiteral("Mail"), true, false, {QStringLiteral("Inbox")}),
        };

        const auto attached = Vocabulary::attach(apps);
        QCOMPARE(stringList(findApp(attached, QStringLiteral("com.purpose.os")).value(QStringLiteral("aliases")).toArray()),
                 QStringList{QStringLiteral("purple s")});
        // Exact saved ID wins; sibling channel must not receive the alias while stable is present.
        QCOMPARE(stringList(findApp(attached, QStringLiteral("com.excalidraw.stable")).value(QStringLiteral("aliases")).toArray()),
                 QStringList{QStringLiteral("excala")});
        QVERIFY(!findApp(attached, QStringLiteral("com.excalidraw.nightly")).contains(QStringLiteral("aliases")));
        // Pre-existing fields and aliases stay intact.
        const auto mail = findApp(attached, QStringLiteral("org.example.mail"));
        QCOMPARE(mail.value(QStringLiteral("running")).toBool(), true);
        QCOMPARE(stringList(mail.value(QStringLiteral("aliases")).toArray()), QStringList{QStringLiteral("Inbox")});

        // Idempotent when called repeatedly.
        const auto attachedTwice = Vocabulary::attach(attached);
        QCOMPARE(attachedTwice, attached);

        // When saved ID is absent and only one channel shares the base name, fall back to it.
        const QJsonArray nightlyOnly{
            appObj(QStringLiteral("com.excalidraw.nightly"), QStringLiteral("Excalidraw (Nightly)"), true),
        };
        const auto fallback = Vocabulary::attach(nightlyOnly);
        QCOMPARE(stringList(findApp(fallback, QStringLiteral("com.excalidraw.nightly")).value(QStringLiteral("aliases")).toArray()),
                 QStringList{QStringLiteral("excala")});

        // When saved ID is absent and multiple channels share the base name, do not guess.
        const QJsonArray ambiguous{
            appObj(QStringLiteral("com.excalidraw.nightly"), QStringLiteral("Excalidraw (Nightly)"), true),
            appObj(QStringLiteral("com.excalidraw.beta"), QStringLiteral("Excalidraw (Beta)"), false),
        };
        const auto noGuess = Vocabulary::attach(ambiguous);
        QVERIFY(!findApp(noGuess, QStringLiteral("com.excalidraw.nightly")).contains(QStringLiteral("aliases")));
        QVERIFY(!findApp(noGuess, QStringLiteral("com.excalidraw.beta")).contains(QStringLiteral("aliases")));
    }

    void syncMergesLearnedHexAppsAndWindowTermsWithoutPersistingTitlesOrSecrets() {
        const auto hexSettings = m_envDir->path() + QStringLiteral("/data/hex/settings.json");
        const QByteArray originalHexSettings = R"({"vocabulary":["Rune",{"term":"T3 Code","sounds_like":["3T Code"]},{"term":"Hexpert","sounds_like":["hex pert"]}],"user_key":"untouched"})";
        QVERIFY(writeFile(hexSettings, originalHexSettings));

        const auto engineSettings = Vocabulary::engineDirectory() + QStringLiteral("/settings.json");
        QVERIFY(writeFile(engineSettings, R"({"custom_key":"keep-me"})"));

        QVERIFY(Vocabulary::learn(QStringLiteral("purple s"), QStringLiteral("com.purpose.os"),
                                  QStringLiteral("Purpose OS (Nightly)")));
        QVERIFY(Vocabulary::learn(QStringLiteral("excala"), QStringLiteral("com.excalidraw.stable"),
                                  QStringLiteral("Excalidraw")));
        QVERIFY(Vocabulary::learn(QStringLiteral("t3 code"), QStringLiteral("com.t3tools.t3code.nightly"),
                                  QStringLiteral("T3 Code (Nightly)")));

        const QJsonArray apps{
            appObj(QStringLiteral("com.purpose.os"), QStringLiteral("Purpose OS (Nightly)"), true),
            appObj(QStringLiteral("com.apple.mail"), QStringLiteral("Mail"), true),
            appObj(QStringLiteral("org.gnome.Nautilus.desktop"), QStringLiteral("Files"), true),
            appObj(QStringLiteral("org.gnome.SystemMonitor.desktop"), QStringLiteral("System Monitor"), true),
            appObj(QStringLiteral("com.apple.accessibility.universalAccessAuthWarn"),
                   QStringLiteral("universalAccessAuthWarn"), true, true),
            appObj(QStringLiteral("org.chromium.helper"), QStringLiteral("Chromium Helper (Aperitif)"), true, true),
            appObj(QStringLiteral("com.example.updater"), QStringLiteral("Updater"), true, true),
            appObj(QStringLiteral("com.excalidraw.stable"), QStringLiteral("Excalidraw"), false),
            appObj(QStringLiteral("com.excalidraw.nightly"), QStringLiteral("Excalidraw (Nightly)"), true),
        };

        const QStringList windowTitles{
            QStringLiteral("Excalidraw Whiteboard"),
            QStringLiteral("! aws-alerts (Channel) - Slack"),
            QStringLiteral("ENG-4810 Feature review"),
            QStringLiteral("https://SecretCorp.io/MySecret"),
            QStringLiteral("alice@SecretDomain.org"),
            QStringLiteral("token=SuperSecret"),
            QStringLiteral("sk_live_BearerSecret"),
            QStringLiteral("1Password — VaultBrand"),
            QStringLiteral("Private Browsing — HiddenBrand"),
            QStringLiteral("Incognito — ShadowBrand"),
            QStringLiteral("SUPERSECRET"),
        };

        QVERIFY(Vocabulary::sync(apps, windowTitles));

        // Global Hex settings must NEVER be modified.
        QCOMPARE(readBytes(hexSettings), originalHexSettings);

        const auto synced = readJson(engineSettings).object();
        QCOMPARE(synced.value(QStringLiteral("custom_key")).toString(), QStringLiteral("keep-me"));
        QCOMPARE(synced.value(QStringLiteral("vocabulary_boost")).toString(), QStringLiteral("normal"));
        QCOMPARE(synced.value(QStringLiteral("labs")).toObject().value(QStringLiteral("vocabulary_spellings")).toBool(), true);

        const auto vocab = synced.value(QStringLiteral("vocabulary")).toArray();
        QHash<QString, QStringList> soundsByTerm;
        QStringList terms;
        for (const auto &v : vocab) {
            const auto obj = v.toObject();
            const auto term = obj.value(QStringLiteral("term")).toString();
            terms.append(term);
            soundsByTerm.insert(term, stringList(obj.value(QStringLiteral("sounds_like")).toArray()));
        }

        QVERIFY(terms.contains(QStringLiteral("Purpose OS")));
        QVERIFY(terms.contains(QStringLiteral("Rune")));
        QVERIFY(terms.contains(QStringLiteral("T3 Code")));
        QVERIFY(terms.contains(QStringLiteral("Hexpert")));
        QVERIFY(terms.contains(QStringLiteral("Excalidraw")));
        QVERIFY(terms.contains(QStringLiteral("Slack")));

        QCOMPARE(soundsByTerm.value(QStringLiteral("Purpose OS")), QStringList{QStringLiteral("purple s")});
        QCOMPARE(soundsByTerm.value(QStringLiteral("T3 Code")), QStringList{QStringLiteral("3T Code")});
        QCOMPARE(soundsByTerm.value(QStringLiteral("Excalidraw")), QStringList{QStringLiteral("excala")});

        for (const auto &excluded : {
                 QStringLiteral("Whiteboard"), QStringLiteral("Feature"), QStringLiteral("ENG-4810"),
                 QStringLiteral("Mail"), QStringLiteral("Files"), QStringLiteral("System Monitor"),
                 QStringLiteral("universalAccessAuthWarn"), QStringLiteral("Chromium Helper (Aperitif)"),
                 QStringLiteral("Updater"), QStringLiteral("SecretCorp"), QStringLiteral("MySecret"),
                 QStringLiteral("SecretDomain"), QStringLiteral("SuperSecret"), QStringLiteral("BearerSecret"),
                 QStringLiteral("VaultBrand"), QStringLiteral("HiddenBrand"), QStringLiteral("ShadowBrand"),
                 QStringLiteral("SUPERSECRET"),
             }) {
            QVERIFY2(!terms.contains(excluded), qPrintable(excluded));
        }

        // Raw window titles must never be persisted on disk.
        const auto rawEngine = readBytes(engineSettings);
        const auto rawAliases = readBytes(Vocabulary::engineDirectory() + QStringLiteral("/learned-aliases.json"));
        QVERIFY(!rawEngine.contains("Excalidraw Whiteboard"));
        QVERIFY(!rawEngine.contains("aws-alerts"));
        QVERIFY(!rawAliases.contains("Slack"));
        QVERIFY(!rawAliases.contains("Whiteboard"));

        // Next sync without window titles drops ephemeral window-derived terms immediately.
        QVERIFY(Vocabulary::sync(apps));
        const auto afterVocab = readJson(engineSettings).object().value(QStringLiteral("vocabulary")).toArray();
        QStringList afterTerms;
        for (const auto &v : afterVocab)
            afterTerms.append(v.toObject().value(QStringLiteral("term")).toString());
        QVERIFY(!afterTerms.contains(QStringLiteral("Slack")));
        QVERIFY(afterTerms.contains(QStringLiteral("Purpose OS")));
    }

    void syncWritesOnlyVerifiedManagedEngineDirsAndRefusesSymlinks() {
        const auto engineDir = Vocabulary::engineDirectory();
        const auto validModel = engineDir + QStringLiteral("/parakeet");
        const auto unmanagedDir = engineDir + QStringLiteral("/shared");
        const auto tamperedDir = engineDir + QStringLiteral("/tampered");
        const auto outsideDir = m_envDir->path() + QStringLiteral("/outside-model");

        QVERIFY(writeFile(validModel + QStringLiteral("/hexpert-model.json"), R"({"id":"parakeet"})"));
        QVERIFY(writeFile(validModel + QStringLiteral("/settings.json"),
                          R"({"keep":"yes","vocabulary_boost":"high"})"));
        QVERIFY(writeFile(unmanagedDir + QStringLiteral("/keep"), "shared"));
        QVERIFY(writeFile(tamperedDir + QStringLiteral("/hexpert-model.json"), R"({"id":"other"})"));
        QVERIFY(writeFile(outsideDir + QStringLiteral("/hexpert-model.json"), R"({"id":"escape"})"));
        QVERIFY(QFile::link(outsideDir, engineDir + QStringLiteral("/escape")));

        // Symlinked global Hex settings must be ignored even on read.
        const auto secretFile = m_envDir->path() + QStringLiteral("/secret-vocab.json");
        QVERIFY(writeFile(secretFile, R"({"vocabulary":["SecretHexTerm"]})"));
        QVERIFY(QDir().mkpath(m_envDir->path() + QStringLiteral("/data/hex")));
        QVERIFY(QFile::link(secretFile, m_envDir->path() + QStringLiteral("/data/hex/settings.json")));
        QVERIFY(Vocabulary::loadHexVocabulary().isEmpty());

        const QJsonArray apps{appObj(QStringLiteral("com.obsidian.desktop"), QStringLiteral("Obsidian"), true)};
        QVERIFY(Vocabulary::sync(apps));

        // Managed model directory receives synced vocabulary while preserving custom keys & boost.
        const auto modelSettings = readJson(validModel + QStringLiteral("/settings.json")).object();
        QCOMPARE(modelSettings.value(QStringLiteral("keep")).toString(), QStringLiteral("yes"));
        QCOMPARE(modelSettings.value(QStringLiteral("vocabulary_boost")).toString(), QStringLiteral("high"));
        QCOMPARE(modelSettings.value(QStringLiteral("vocabulary")).toArray().at(0).toObject().value(QStringLiteral("term")).toString(),
                 QStringLiteral("Obsidian"));

        // Unmanaged, tampered, and symlinked targets must never be written.
        QVERIFY(!QFileInfo::exists(unmanagedDir + QStringLiteral("/settings.json")));
        QVERIFY(!QFileInfo::exists(tamperedDir + QStringLiteral("/settings.json")));
        QVERIFY(!QFileInfo::exists(outsideDir + QStringLiteral("/settings.json")));

        // Path traversal and unmanaged directories are rejected by syncModelDirectory.
        QVERIFY(!Vocabulary::syncModelDirectory(unmanagedDir));
        QVERIFY(!Vocabulary::syncModelDirectory(engineDir + QStringLiteral("/../outside-model")));

        // Symlinked engine root itself is refused without writing outside.
        const auto outsideEngine = m_envDir->path() + QStringLiteral("/outside-engine");
        QVERIFY(QDir().mkpath(outsideEngine));
        QVERIFY(QDir(engineDir).removeRecursively());
        QVERIFY(QFile::link(outsideEngine, engineDir));
        QVERIFY(!Vocabulary::learn(QStringLiteral("escape"), QStringLiteral("com.a"), QStringLiteral("Alpha")));
        QVERIFY(!Vocabulary::sync(apps));
        QVERIFY(!QFileInfo::exists(outsideEngine + QStringLiteral("/learned-aliases.json")));
        QVERIFY(!QFileInfo::exists(outsideEngine + QStringLiteral("/settings.json")));
    }

    void mergeRespectsPriorityOrderCapAndCorruptHexSettings() {
        // Corrupt global Hex settings degrade cleanly without modifying the file.
        const auto hexSettings = m_envDir->path() + QStringLiteral("/data/hex/settings.json");
        QVERIFY(writeFile(hexSettings, "{broken"));
        QVERIFY(Vocabulary::loadHexVocabulary().isEmpty());
        QCOMPARE(readBytes(hexSettings), QByteArray("{broken"));

        const QList<Vocabulary::Alias> learned{
            {QStringLiteral("first sound"), QStringLiteral("a.1"), QStringLiteral("LearnedApp")},
            {QStringLiteral("second sound"), QStringLiteral("a.1"), QStringLiteral("LearnedApp")},
        };
        const QList<Vocabulary::Entry> hexEntries{
            {QStringLiteral("HexTerm"), {QStringLiteral("hex term")}},
        };
        const QJsonArray apps{
            appObj(QStringLiteral("a.installed"), QStringLiteral("InstalledApp"), false),
            appObj(QStringLiteral("a.running"), QStringLiteral("RunningApp"), true),
        };
        const QStringList windowTerms{QStringLiteral("WindowBrand")};

        const auto own = Vocabulary::merge(learned, hexEntries, apps, windowTerms, 2, {{QStringLiteral("hexterm"), {QStringLiteral("hacks term")}}});
        QCOMPARE(own.size(), 2);
        QCOMPARE(own.at(0), (Vocabulary::Entry{QStringLiteral("hexterm"), {QStringLiteral("hacks term"), QStringLiteral("hex term")}}));
        QCOMPARE(own.at(1).term, QStringLiteral("LearnedApp"));

        const auto full = Vocabulary::merge(learned, hexEntries, apps, windowTerms, 10);
        QCOMPARE(full.size(), 5);
        QCOMPARE(full.at(0).term, QStringLiteral("LearnedApp"));
        QCOMPARE(full.at(0).soundsLike, (QStringList{QStringLiteral("first sound"), QStringLiteral("second sound")}));
        QCOMPARE(full.at(1).term, QStringLiteral("HexTerm"));
        QCOMPARE(full.at(2).term, QStringLiteral("RunningApp"));
        QCOMPARE(full.at(3).term, QStringLiteral("WindowBrand"));
        QCOMPARE(full.at(4).term, QStringLiteral("InstalledApp"));

        // Max entries cap keeps highest-priority entries while still merging sounds_like onto existing terms.
        const auto capped = Vocabulary::merge(learned, hexEntries, apps, windowTerms, 3);
        QCOMPARE(capped.size(), 3);
        QCOMPARE(capped.at(0).term, QStringLiteral("LearnedApp"));
        QCOMPARE(capped.at(0).soundsLike.size(), 2);
        QCOMPARE(capped.at(1).term, QStringLiteral("HexTerm"));
        QCOMPARE(capped.at(2).term, QStringLiteral("RunningApp"));
    }

    void appsChoicesAttachesLearnedAliases() {
        const auto desktopPath = m_envDir->path() + QStringLiteral("/data/applications/org.example.PurposeOS.desktop");
        QVERIFY(writeFile(desktopPath,
                          "[Desktop Entry]\n"
                          "Type=Application\n"
                          "Name=Purpose OS (Nightly)\n"
                          "Exec=/bin/true\n"));
        QVERIFY(Vocabulary::learn(QStringLiteral("purple s"), QStringLiteral("org.example.PurposeOS.desktop"),
                                  QStringLiteral("Purpose OS (Nightly)")));

        const Apps apps;
        const auto choices = apps.choices();
        const auto purpose = findApp(choices, QStringLiteral("org.example.PurposeOS.desktop"));
        QVERIFY(!purpose.isEmpty());
        QCOMPARE(stringList(purpose.value(QStringLiteral("aliases")).toArray()),
                 QStringList{QStringLiteral("purple s")});
        QCOMPARE(Vocabulary::attach(choices), choices);
    }

    void modelStoreInstallSeedsVocabularyAndHexServiceReloadsOnVocabChange() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        connect(&server, &QTcpServer::newConnection, this, [&server] {
            auto *socket = server.nextPendingConnection();
            auto buffer = std::make_shared<QByteArray>();
            connect(socket, &QTcpSocket::readyRead, socket, [socket, buffer] {
                buffer->append(socket->readAll());
                const qsizetype headerEnd = buffer->indexOf("\r\n\r\n");
                if (headerEnd < 0)
                    return;
                qsizetype contentLength = 0;
                for (const auto &line : buffer->left(headerEnd).split('\n')) {
                    if (line.toLower().startsWith("content-length:"))
                        contentLength = line.mid(15).trimmed().toLongLong();
                }
                if (buffer->size() < headerEnd + 4 + contentLength)
                    return;
                buffer->clear();
                const QByteArray body = R"({"transcript":"ok"})";
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: "
                              + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });

        const auto startLog = m_envDir->path() + QStringLiteral("/service-starts.log");
        const auto fakeHex = m_envDir->path() + QStringLiteral("/fake-hex");
        QByteArray script =
            "case \"$*\" in\n"
            "  'model install private-model')\n"
            "    /usr/bin/mkdir -p \"$HOME/models\" && echo ok > \"$HOME/models/m.gguf\";;\n"
            "  'service --embedded')\n"
            "    if [ -n \"$HEX_APPLICATION_SUPPORT_DIR\" ] && [ -f \"$HEX_APPLICATION_SUPPORT_DIR/settings.json\" ]; then\n"
            "      printf '%s\\n' \"$(/usr/bin/cat \"$HEX_APPLICATION_SUPPORT_DIR/settings.json\")\" >> \"@STARTLOG@\"\n"
            "    else\n"
            "      echo \"NO_SETTINGS:$HEX_APPLICATION_SUPPORT_DIR\" >> \"@STARTLOG@\"\n"
            "    fi\n"
            "    echo '{\"type\":\"ready\",\"pid\":'$$',\"token\":\"tok\",\"url\":\"http://127.0.0.1:@PORT@\"}'\n"
            "    read -r line || exit 0;;\n"
            "  *) exit 1;;\n"
            "esac";
        script.replace("@PORT@", QByteArray::number(server.serverPort()));
        script.replace("@STARTLOG@", startLog.toUtf8());
        QVERIFY(writeScript(fakeHex, script));
        QVERIFY(writeFile(Settings::folder() + QStringLiteral("/config.json"),
                          QJsonDocument(QJsonObject{{QStringLiteral("hexPath"), fakeHex}}).toJson()));

        // Sync vocabulary BEFORE installing the private model.
        const QJsonArray apps{
            appObj(QStringLiteral("com.purpose.os"), QStringLiteral("Purpose OS (Nightly)"), true),
        };
        QVERIFY(Vocabulary::sync(apps));

        ModelStore store;
        store.merge(QJsonArray{QJsonObject{
            {QStringLiteral("id"), QStringLiteral("private-model")},
            {QStringLiteral("name"), QStringLiteral("Private Model")},
            {QStringLiteral("installed"), false},
            {QStringLiteral("source"), QStringLiteral("download")},
        }});
        QSignalSpy installed(&store, &ModelStore::installed);
        store.install(QStringLiteral("private-model"));
        QVERIFY(installed.wait(5000));

        const auto modelDir = ModelStore::directory(QStringLiteral("private-model"));
        QVERIFY(!modelDir.isEmpty());
        const auto seeded = readJson(modelDir + QStringLiteral("/settings.json")).object();
        QCOMPARE(seeded.value(QStringLiteral("vocabulary")).toArray().at(0).toObject().value(QStringLiteral("term")).toString(),
                 QStringLiteral("Purpose OS"));

        // Warm HexService reuses the process when vocabulary is unchanged, and restarts when vocabulary changes.
        HexService service;
        QSignalSpy done(&service, &HexService::finished);

        service.transcribe(QStringLiteral("private-model"), QStringLiteral("en"), QByteArray(3200, 0));
        QVERIFY(done.wait(5000));
        done.clear();

        service.transcribe(QStringLiteral("private-model"), QStringLiteral("en"), QByteArray(3200, 0));
        QVERIFY(done.wait(5000));
        done.clear();

        auto starts = readBytes(startLog).split('\n');
        starts.removeAll(QByteArray{});
        QCOMPARE(starts.size(), 1);
        QVERIFY2(starts.at(0).contains("Purpose OS"), starts.at(0).constData());
        QVERIFY(!starts.at(0).contains("purple s"));

        // Learn a new alias and sync -> HexService detects settings.json update and reloads.
        QVERIFY(Vocabulary::learn(QStringLiteral("purple s"), QStringLiteral("com.purpose.os"),
                                  QStringLiteral("Purpose OS (Nightly)")));
        QVERIFY(Vocabulary::sync(apps));

        service.transcribe(QStringLiteral("private-model"), QStringLiteral("en"), QByteArray(3200, 0));
        QVERIFY(done.wait(5000));
        done.clear();

        starts = readBytes(startLog).split('\n');
        starts.removeAll(QByteArray{});
        QCOMPARE(starts.size(), 2);
        QVERIFY(starts.at(1).contains("purple s"));

        // Shared model transcription (empty directory) switches process and never creates global Hex settings.
        const auto globalHexSettings = m_envDir->path() + QStringLiteral("/data/hex/settings.json");
        QVERIFY(!QFileInfo::exists(globalHexSettings));
        service.transcribe({}, {}, QByteArray(3200, 0));
        QVERIFY(done.wait(5000));
        QVERIFY(!QFileInfo::exists(globalHexSettings));
        starts = readBytes(startLog).split('\n');
        starts.removeAll(QByteArray{});
        QCOMPARE(starts.size(), 3);
        QVERIFY(starts.at(2).startsWith("NO_SETTINGS:"));
    }
};

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    VocabularyTest tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "vocabulary_test.moc"
