#include "hexfollower.h"
#include "hexservice.h"
#include "history.h"
#include "meeting.h"
#include "modelstore.h"
#include "settings.h"
#include "speech.h"
#include "speechcatalog.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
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

QString configFile() {
    return Settings::folder() + "/config.json";
}

bool writeConfig(const QJsonObject &object) {
    return writeFile(configFile(), QJsonDocument(object).toJson());
}

void removeConfig() {
    QFile::remove(configFile());
}

void clearDir(const QString &path) {
    QDir(path).removeRecursively();
}

} // namespace

class HexPathTest : public QObject {
    Q_OBJECT

private slots:
    void init() {
        removeConfig();
        qputenv("PATH", "");
        for (const auto &rel : {"bin", ".local/bin", ".cargo/bin", ".local/share/mise/shims", ".nix-profile/bin", "custom", "pathbin"})
            clearDir(QDir::home().filePath(rel));
    }

    void explicitHexPathPrecedenceAndValidation() {
        const auto pathBin = QDir::home().filePath("pathbin");
        const auto pathHex = pathBin + "/hex";
        const auto localHex = QDir::home().filePath(".local/bin/hex");
        const auto customDir = QDir::home().filePath("custom");
        const auto customHex = customDir + "/my-hex";
        const auto nonExec = customDir + "/not-exec";
        const auto linkHex = customDir + "/hex-link";
        const auto brokenLink = customDir + "/broken-link";

        QVERIFY(writeScript(pathHex, "exit 0"));
        QVERIFY(writeScript(localHex, "exit 0"));
        QVERIFY(writeScript(customHex, "exit 0"));
        QVERIFY(writeFile(nonExec, "#!/bin/sh\nexit 0\n"));
        QVERIFY(QFile::setPermissions(nonExec, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
        QVERIFY(QFile::link(customHex, linkHex));
        QVERIFY(QFile::link(customDir + "/missing-target", brokenLink));
        qputenv("PATH", pathBin.toUtf8());

        // Unset hexPath prefers PATH over user-local fallback.
        QCOMPARE(Speech::executable(), pathHex);

        // Explicit absolute path takes precedence over PATH and user-local bins.
        QVERIFY(writeConfig({{"hexPath", customHex}}));
        QCOMPARE(Speech::executable(), customHex);

        // Explicit ~/ path expands against HOME and takes precedence.
        QVERIFY(writeConfig({{"hexPath", "~/custom/my-hex"}}));
        QCOMPARE(Speech::executable(), customHex);

        // Symlink to an executable preserves its own cleaned absolute path.
        QVERIFY(writeConfig({{"hexPath", linkHex}}));
        QCOMPARE(Speech::executable(), linkHex);

        // Invalid explicit values must NOT fall back to PATH or user-local bins.
        const QStringList invalidPaths{
            customDir + "/does-not-exist",
            QStringLiteral("~/custom/does-not-exist"),
            QStringLiteral("hex"),
            QStringLiteral("./custom/my-hex"),
            QStringLiteral("custom/my-hex"),
            QStringLiteral("~"),
            customDir,
            nonExec,
            brokenLink,
            customHex + QStringLiteral(" --json"),
            QStringLiteral("   "),
        };
        for (const auto &bad : invalidPaths) {
            QVERIFY(writeConfig({{"hexPath", bad}}));
            QVERIFY2(Speech::executable().isEmpty(), qPrintable(QStringLiteral("Expected empty for hexPath: %1").arg(bad)));
        }

        // Empty hexPath restores PATH discovery.
        QVERIFY(writeConfig({{"hexPath", ""}}));
        QCOMPARE(Speech::executable(), pathHex);
    }

    void guiLaunchPathDiscoveryWithoutPath() {
        qputenv("PATH", "");
        QVERIFY(Speech::executable().isEmpty());

        const auto localHex = QDir::home().filePath(".local/bin/hex");
        const auto cargoHex = QDir::home().filePath(".cargo/bin/hex");
        const auto homeBinHex = QDir::home().filePath("bin/hex");
        const auto miseHex = QDir::home().filePath(".local/share/mise/shims/hex");
        const auto nixHex = QDir::home().filePath(".nix-profile/bin/hex");
        const auto pathBin = QDir::home().filePath("pathbin");
        const auto pathHex = pathBin + "/hex";

        // Non-executable entry in an earlier dir is skipped in favor of a valid later dir.
        QVERIFY(writeFile(localHex, "#!/bin/sh\nexit 0\n"));
        QVERIFY(QFile::setPermissions(localHex, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
        QVERIFY(writeScript(cargoHex, "exit 0"));
        QCOMPARE(Speech::executable(), cargoHex);

        // Making ~/.local/bin/hex executable gives it priority over ~/.cargo/bin/hex.
        QVERIFY(QFile::setPermissions(localHex, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        QCOMPARE(Speech::executable(), localHex);

        // PATH still beats ~/.local/bin when present.
        QVERIFY(writeScript(pathHex, "exit 0"));
        qputenv("PATH", pathBin.toUtf8());
        QCOMPARE(Speech::executable(), pathHex);

        // Fall back through remaining user-local conventions with empty PATH.
        qputenv("PATH", "");
        QVERIFY(QFile::remove(localHex));
        QVERIFY(QFile::remove(cargoHex));
        QVERIFY(writeScript(homeBinHex, "exit 0"));
        QCOMPARE(Speech::executable(), homeBinHex);

        QVERIFY(QFile::remove(homeBinHex));
        QVERIFY(writeScript(miseHex, "exit 0"));
        QCOMPARE(Speech::executable(), miseHex);

        QVERIFY(QFile::remove(miseHex));
        QVERIFY(writeScript(nixHex, "exit 0"));
        QCOMPARE(Speech::executable(), nixHex);
    }

    void consumersUseConfiguredHexAndHandleMissingCleanly() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        connect(&server, &QTcpServer::newConnection, this, [&server] {
            auto *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [socket] {
                if (!socket->peek(socket->bytesAvailable()).contains("\r\n\r\n"))
                    return;
                const auto req = socket->readAll();
                const QByteArray body = req.startsWith("GET /models ")
                    ? QByteArray(R"([{"id":"local","name":"Local","installed":true,"languages":["en"]}])")
                    : QByteArray(R"({"transcript":"hello from service"})");
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
                              + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });

        const auto customHex = QDir::home().filePath("custom/hex-custom");
        QByteArray script =
            "case \"$*\" in\n"
            "  'transcribe --json /dev/stdin')\n"
            "    /usr/bin/cat >/dev/null\n"
            "    echo '{\"status\":\"transcript\",\"text\":\"hello from cli\"}';;\n"
            "  'model list --json')\n"
            "    echo '{\"status\":\"error\",\"code\":\"not-running\"}'; exit 3;;\n"
            "  'model status')\n"
            "    printf 'installed\\tverified\\tLocal\\t/unused\\n';;\n"
            "  'service --embedded')\n"
            "    echo '{\"type\":\"ready\",\"pid\":'$$',\"token\":\"tok\",\"url\":\"http://127.0.0.1:PORT\"}'\n"
            "    read -r line || exit 0;;\n"
            "  'model install private')\n"
            "    /usr/bin/mkdir -p \"$HOME/models\" && echo ok > \"$HOME/models/m.gguf\";;\n"
            "  'meetings list --json --limit 1')\n"
            "    echo '{\"meetings\":[{\"id\":\"1795901338730-39547\",\"title\":\"Standup\",\"in_progress\":true}]}';;\n"
            "  *) exit 1;;\n"
            "esac";
        QVERIFY(writeScript(customHex, script.replace("PORT", QByteArray::number(server.serverPort()))));
        QVERIFY(writeConfig({{"hexPath", "~/custom/hex-custom"}, {"meetingsEnabled", true}}));

        // 1. Speech::transcribe uses ~/ hexPath even with empty PATH.
        {
            QProcess p;
            QVERIFY(Speech::transcribe(p, QByteArray(3200, 0), {}, {}));
            QCOMPARE(p.program(), customHex);
            QVERIFY(p.waitForFinished(3000));
            QCOMPARE(p.exitCode(), 0);
            QVERIFY(p.readAllStandardOutput().contains("hello from cli"));
        }

        // 2. SpeechCatalog uses ~/ hexPath for list, status, and embedded service.
        {
            SpeechCatalog catalog;
            QSignalSpy loaded(&catalog, &SpeechCatalog::loaded);
            catalog.refresh();
            QVERIFY(loaded.wait(5000));
            QCOMPARE(loaded.first().at(0).toJsonValue().toArray().size(), 1);
            QCOMPARE(loaded.first().at(1).toString(), QStringLiteral("Local"));
        }

        // 3. ModelStore::install uses ~/ hexPath.
        {
            ModelStore store;
            store.merge(QJsonArray{QJsonObject{{"id", "private"}, {"name", "Private"}, {"installed", false}, {"source", "download"}}});
            QSignalSpy installed(&store, &ModelStore::installed);
            store.install("private");
            QVERIFY(installed.wait(5000));
            QCOMPARE(installed.first().at(0).toString(), QStringLiteral("private"));
            store.remove("private");
        }

        // 4. HexFollower uses ~/ hexPath.
        {
            HexFollower follower;
            QSignalSpy snap(&follower, &HexFollower::snapshot);
            follower.enable(true);
            QVERIFY(snap.wait(5000));
            QCOMPARE(snap.first().at(0).toJsonObject().value("id").toString(), QStringLiteral("1795901338730-39547"));
            follower.enable(false);
        }

        // 5. Meeting::start uses hexPath when hex is not in PATH, and rejects invalid hexPath even when PATH has hex.
        const auto pathBin = QDir::home().filePath("pathbin");
        QVERIFY(writeScript(pathBin + "/pw-record", "exec /usr/bin/cat"));
        qputenv("PATH", pathBin.toUtf8());
        {
            Settings settings;
            History history(settings);
            Meeting meeting(settings, history);
            QVERIFY(meeting.start("Configured"));
            QVERIFY(meeting.recording());
            QSignalSpy ended(&meeting, &Meeting::ended);
            meeting.stop();
            QVERIFY(ended.wait(5000));
            QVERIFY(history.erase(meeting.id()));
        }

        QVERIFY(writeScript(pathBin + "/hex", "exit 0"));
        QVERIFY(writeConfig({{"hexPath", "/nonexistent/hex-bin"}, {"meetingsEnabled", true}}));

        {
            Settings settings;
            History history(settings);
            Meeting meeting(settings, history);
            QVERIFY(!meeting.start("Test"));
            QVERIFY(!meeting.problem().isEmpty());
        }

        // 6. All consumers handle invalid/missing executable cleanly without hanging QProcess.
        {
            QProcess p;
            QVERIFY(!Speech::transcribe(p, QByteArray(3200, 0), {}, {}));
            QCOMPARE(p.state(), QProcess::NotRunning);
        }
        {
            SpeechCatalog catalog;
            QSignalSpy loaded(&catalog, &SpeechCatalog::loaded);
            catalog.refresh();
            QCOMPARE(loaded.count(), 1);
            QVERIFY(loaded.first().at(0).toJsonValue().isUndefined() || loaded.first().at(0).toJsonValue().isNull());
        }
        {
            HexService service;
            QSignalSpy done(&service, &HexService::finished);
            service.transcribe({}, {}, QByteArray(3200, 0));
            QCOMPARE(done.count(), 1);
            QVERIFY(done.first().at(0).value<QJsonDocument>().isNull());
            QVERIFY(!service.busy());
        }
        {
            HexFollower follower;
            QSignalSpy failed(&follower, &HexFollower::failed);
            follower.enable(true);
            QCOMPARE(failed.count(), 1);
            follower.enable(false);
        }
        {
            ModelStore store;
            store.merge(QJsonArray{QJsonObject{{"id", "private"}, {"name", "Private"}, {"installed", false}, {"source", "download"}}});
            store.install("private");
            QVERIFY(store.installing().isEmpty());
            QVERIFY(!store.problem().isEmpty());
        }
    }

    void embeddedServiceInvalidatesStaleProcessWhenHexPathChanges() {
        auto startServer = [this](QTcpServer &server, const QByteArray &transcript) {
            QVERIFY(server.listen(QHostAddress::LocalHost));
            connect(&server, &QTcpServer::newConnection, this, [&server, transcript] {
                auto *socket = server.nextPendingConnection();
                auto buffer = std::make_shared<QByteArray>();
                connect(socket, &QTcpSocket::readyRead, socket, [socket, buffer, transcript] {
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
                    const QByteArray body = "{\"transcript\":\"" + transcript + "\"}";
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: "
                                  + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                    socket->disconnectFromHost();
                });
            });
        };

        QTcpServer serverA;
        QTcpServer serverB;
        startServer(serverA, "from-a");
        startServer(serverB, "from-b");

        const auto hexA = QDir::home().filePath("custom/hex-a");
        const auto hexB = QDir::home().filePath("custom/hex-b");
        const auto startsA = QDir::home().filePath("custom/starts-a");
        auto makeServiceScript = [](quint16 port, const QString &logPath = {}) {
            QByteArray script;
            if (!logPath.isEmpty())
                script += "echo start >> \"" + logPath.toUtf8() + "\"\n";
            script += "echo '{\"type\":\"ready\",\"pid\":'$$',\"token\":\"tok\",\"url\":\"http://127.0.0.1:"
                + QByteArray::number(port) + "\"}'\nread -r line || exit 0";
            return script;
        };
        QVERIFY(writeScript(hexA, makeServiceScript(serverA.serverPort(), startsA)));
        QVERIFY(writeScript(hexB, makeServiceScript(serverB.serverPort())));

        HexService service;
        QSignalSpy done(&service, &HexService::finished);

        // Start warm embedded service with hex-a and confirm reuse when hexPath is unchanged.
        QVERIFY(writeConfig({{"hexPath", hexA}}));
        service.transcribe({}, {}, QByteArray(3200, 0));
        QVERIFY(done.wait(5000));
        QCOMPARE(done.takeFirst().at(0).value<QJsonDocument>().object().value("transcript").toString(), QStringLiteral("from-a"));

        service.transcribe({}, {}, QByteArray(3200, 0));
        QVERIFY(done.wait(5000));
        QCOMPARE(done.takeFirst().at(0).value<QJsonDocument>().object().value("transcript").toString(), QStringLiteral("from-a"));
        {
            QFile log(startsA);
            QVERIFY(log.open(QIODevice::ReadOnly));
            QCOMPARE(log.readAll().trimmed(), QByteArray("start"));
        }

        // Switch hexPath to hex-b; HexService must replace stale hex-a process.
        QVERIFY(writeConfig({{"hexPath", hexB}}));
        service.transcribe({}, {}, QByteArray(3200, 0));
        QVERIFY(done.wait(5000));
        QCOMPARE(done.takeFirst().at(0).value<QJsonDocument>().object().value("transcript").toString(), QStringLiteral("from-b"));

        // Switch hexPath to an invalid path; HexService must stop stale hex-b and fail cleanly.
        QVERIFY(writeConfig({{"hexPath", "/nonexistent/hex-c"}}));
        service.transcribe({}, {}, QByteArray(3200, 0));
        QCOMPARE(done.count(), 1);
        QVERIFY(done.takeFirst().at(0).value<QJsonDocument>().isNull());
        QVERIFY(!service.busy());
    }
};

int main(int argc, char **argv) {
    QTemporaryDir home;
    if (!home.isValid())
        return 1;
    for (auto key : {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"})
        qputenv(key, home.path().toUtf8());
    qunsetenv("HYPRLAND_INSTANCE_SIGNATURE");
    qunsetenv("DBUS_SESSION_BUS_ADDRESS");
    qputenv("PATH", "");
    QCoreApplication app(argc, argv);
    HexPathTest tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "hexpath_test.moc"
