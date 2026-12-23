#include "backend.h"
#include "chimes.h"

#include <QApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <cerrno>
#include <csignal>
#include <sys/stat.h>

namespace {
bool writeFile(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(contents) == contents.size();
}

QByteArray readFile(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

bool installTool(const QString &name, const QByteArray &script) {
    const auto path = QDir::home().filePath("bin/" + name);
    return writeFile(path, "#!/bin/sh\n" + script + "\n")
        && QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
}

bool installPythonTool(const QString &name, const QByteArray &script) {
    const auto path = QDir::home().filePath("bin/" + name);
    return writeFile(path, "#!/usr/bin/python3\n" + script + "\n")
        && QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
}

bool waitForFile(const QString &path, int lines = 0) {
    QFileSystemWatcher watcher({QFileInfo(path).absolutePath()});
    QEventLoop loop;
    const auto ready = [&] {
        if (!QFileInfo::exists(path))
            return false;
        if (!lines)
            return true;
        if (!watcher.files().contains(path))
            watcher.addPath(path);
        return readFile(path).count('\n') >= lines;
    };
    const auto changed = [&] {
        if (ready())
            loop.quit();
    };
    QObject::connect(&watcher, &QFileSystemWatcher::directoryChanged, &loop, changed);
    QObject::connect(&watcher, &QFileSystemWatcher::fileChanged, &loop, changed);
    if (!ready()) {
        QTimer::singleShot(5000, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return ready();
}

QList<QJsonObject> readLog(const QString &path) {
    QList<QJsonObject> entries;
    for (const auto &line : readFile(path).split('\n')) {
        if (line.trimmed().isEmpty())
            continue;
        entries.append(QJsonDocument::fromJson(line).object());
    }
    return entries;
}

bool installStubbornPlayer(const QString &marker) {
    return installPythonTool("pw-play", QByteArray(R"PY(
import json, os, signal, sys
signal.signal(signal.SIGTERM, signal.SIG_IGN)
path = ")PY") + marker.toUtf8() + QByteArray(R"PY("
with open(path + ".part", "w", encoding="utf-8") as fh:
    json.dump({"pid": os.getpid(), "path": sys.argv[-1]}, fh)
os.replace(path + ".part", path)
while True:
    signal.pause()
)PY"));
}

bool installLoggingPlayer(const QString &logPath) {
    const QByteArray script = QByteArray(R"PY(
import hashlib, json, os, sys
args = sys.argv[1:]
wav = args[-1] if args else ""
data = open(wav, "rb").read() if wav and os.path.isfile(wav) else b""
entry = {
    "args": args,
    "name": os.path.basename(wav),
    "size": len(data),
    "sha256": hashlib.sha256(data).hexdigest(),
    "riff": data[:4].decode("ascii", "replace"),
    "wave": data[8:12].decode("ascii", "replace"),
    "path": wav,
}
with open(")PY") + logPath.toUtf8() + QByteArray(R"PY(", "a", encoding="utf-8") as fh:
    fh.write(json.dumps(entry) + "\n")
)PY");
    return installPythonTool("pw-play", script);
}

QStringList playedNames(const QString &logPath) {
    QStringList names;
    for (const auto &entry : readLog(logPath))
        names.append(entry["name"].toString());
    return names;
}

void cleanScratch() {
    QDir home = QDir::home();
    for (const auto &entry : home.entryList(QDir::Files))
        home.remove(entry);
    QDir bin(home.filePath("bin"));
    for (const auto &entry : bin.entryList(QDir::Files))
        bin.remove(entry);
    QDir(home.filePath("hexpert")).removeRecursively();
}
}

class ChimesTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QVERIFY(QDir::home().mkpath("bin"));
        QVERIFY(QDir::home().mkpath("applications"));
        const auto entry = QByteArray("[Desktop Entry]\nType=Application\nName=Chromium\nExec=/usr/bin/true\n");
        QVERIFY(writeFile(QDir::home().filePath("applications/chromium.desktop"), entry));
    }

    void init() {
        cleanScratch();
    }

    void playsAllThreeBundledSoundsWithExpectedArgsAndBytes() {
        const auto log = QDir::home().filePath("chimes.jsonl");
        QVERIFY(installLoggingPlayer(log));

        Chimes chimes;
        struct Case {
            Chimes::Sound sound;
            const char *resource;
            const char *name;
        };
        const Case cases[] = {
            {Chimes::Sound::Listening, ":/sounds/minimal-on.wav", "minimal-on.wav"},
            {Chimes::Sound::Stopped, ":/sounds/minimal-off.wav", "minimal-off.wav"},
            {Chimes::Sound::Question, ":/sounds/question.wav", "question.wav"},
        };

        int expected = 0;
        for (const auto &item : cases) {
            const QByteArray bytes = readFile(QString::fromLatin1(item.resource));
            QVERIFY(!bytes.isEmpty());
            chimes.play(item.sound);
            ++expected;
            QVERIFY(waitForFile(log, expected));
            const auto entry = readLog(log).last();
            const auto args = entry["args"].toArray();
            QCOMPARE(args.size(), 3);
            QCOMPARE(args[0].toString(), QStringLiteral("--media-role"));
            QCOMPARE(args[1].toString(), QStringLiteral("Notification"));
            QCOMPARE(entry["name"].toString(), QString::fromLatin1(item.name));
            QCOMPARE(entry["riff"].toString(), QStringLiteral("RIFF"));
            QCOMPARE(entry["wave"].toString(), QStringLiteral("WAVE"));
            QCOMPARE(entry["size"].toInt(), bytes.size());
            QCOMPARE(readFile(entry["path"].toString()), bytes);
        }
    }

    void replacementCancelsRunningSoundWithoutBlocking() {
        const auto marker1 = QDir::home().filePath("play1.json");
        const auto marker2 = QDir::home().filePath("play2.json");
        const auto term1 = QDir::home().filePath("term1");
        const QByteArray script = QByteArray(R"PY(
import json, os, signal, sys
name = os.path.basename(sys.argv[-1])
m1 = ")PY") + marker1.toUtf8() + QByteArray(R"PY("
m2 = ")PY") + marker2.toUtf8() + QByteArray(R"PY("
t1 = ")PY") + term1.toUtf8() + QByteArray(R"PY("
first = not os.path.exists(m1)
if first:
    def on_term(_sig, _frame):
        open(t1, "wb").close()
        sys.exit(0)
    signal.signal(signal.SIGTERM, on_term)
path = m1 if first else m2
with open(path + ".part", "w", encoding="utf-8") as fh:
    json.dump({"pid": os.getpid(), "name": name}, fh)
os.replace(path + ".part", path)
if first:
    signal.pause()
)PY");
        QVERIFY(installPythonTool("pw-play", script));

        Chimes chimes;
        chimes.play(Chimes::Sound::Listening);
        QVERIFY(waitForFile(marker1));
        const auto first = QJsonDocument::fromJson(readFile(marker1)).object();
        QCOMPARE(first["name"].toString(), QStringLiteral("minimal-on.wav"));
        const qint64 pid1 = first["pid"].toInteger();
        QVERIFY(pid1 > 0);

        auto *player = chimes.findChild<QProcess *>();
        QVERIFY(player);
        QSignalSpy finished(player, &QProcess::finished);
        chimes.play(Chimes::Sound::Stopped);
        QVERIFY(finished.isEmpty());

        QVERIFY(waitForFile(term1));
        QVERIFY(!finished.isEmpty() || finished.wait());
        QVERIFY(::kill(pid1, 0) == -1 && errno == ESRCH);
        QVERIFY(waitForFile(marker2));
        const auto second = QJsonDocument::fromJson(readFile(marker2)).object();
        QCOMPARE(second["name"].toString(), QStringLiteral("minimal-off.wav"));
    }

    void stopForceKillsStubbornPlayerAsync() {
        const auto marker = QDir::home().filePath("stubborn.json");
        QVERIFY(installStubbornPlayer(marker));

        Chimes chimes;
        chimes.play(Chimes::Sound::Listening);
        QVERIFY(waitForFile(marker));
        const qint64 pid = QJsonDocument::fromJson(readFile(marker)).object()["pid"].toInteger();
        QVERIFY(pid > 0);

        auto *player = chimes.findChild<QProcess *>();
        QVERIFY(player);
        QSignalSpy finished(player, &QProcess::finished);
        chimes.stop();
        QVERIFY(finished.isEmpty());
        QVERIFY(finished.wait());
        QVERIFY(::kill(pid, 0) == -1 && errno == ESRCH);
    }

    void coalescesSameTickReplacementAndCancel() {
        const auto log = QDir::home().filePath("coalesce.jsonl");
        QVERIFY(installLoggingPlayer(log));

        Chimes chimes;
        chimes.play(Chimes::Sound::Listening);
        chimes.stop();
        QCoreApplication::processEvents();
        QVERIFY(readLog(log).isEmpty());

        chimes.play(Chimes::Sound::Listening);
        chimes.play(Chimes::Sound::Stopped);
        QVERIFY(waitForFile(log, 1));
        QCoreApplication::processEvents();
        QCOMPARE(playedNames(log), QStringList({"minimal-off.wav"}));
    }

    void destructionReapsRunningPlayerAndCleansTempFiles() {
        const auto marker = QDir::home().filePath("destroy.json");
        QVERIFY(installStubbornPlayer(marker));

        qint64 pid = 0;
        QString wavPath;
        {
            Chimes chimes;
            chimes.play(Chimes::Sound::Question);
            QVERIFY(waitForFile(marker));
            const auto info = QJsonDocument::fromJson(readFile(marker)).object();
            pid = info["pid"].toInteger();
            wavPath = info["path"].toString();
            QVERIFY(pid > 0);
            QVERIFY(QFileInfo::exists(wavPath));
        }

        QVERIFY(::kill(pid, 0) == -1 && errno == ESRCH);
        QVERIFY(!QFileInfo::exists(wavPath));
        QVERIFY(!QDir(QFileInfo(wavPath).absolutePath()).exists());
    }

    void missingAndFailingPwPlayDegradeSilently() {
        const auto log = QDir::home().filePath("after_failure.jsonl");

        Chimes chimes;
        chimes.play(Chimes::Sound::Listening);
        QCoreApplication::processEvents();

        QVERIFY(installTool("pw-play", "exit 1"));
        chimes.play(Chimes::Sound::Listening);
        QCoreApplication::processEvents();

        QVERIFY(installLoggingPlayer(log));
        chimes.play(Chimes::Sound::Stopped);
        QVERIFY(waitForFile(log, 1));
        QCOMPARE(playedNames(log), QStringList({"minimal-off.wav"}));
    }

    void backendOneShotVoiceAndDictationPlayListeningAndStoppedOnce() {
        const auto log = QDir::home().filePath("oneshot.jsonl");
        QVERIFY(installLoggingPlayer(log));
        QVERIFY(installTool("hex", "echo '{\"status\":\"transcript\",\"text\":\"\"}'"));
        QVERIFY(installTool("pw-record", "exec /usr/bin/cat"));

        Backend backend;
        QSignalSpy changes(&backend, &Backend::changed);

        backend.toggle();
        QCOMPARE(backend.state(), Backend::Listening);
        QVERIFY(waitForFile(log, 1));
        QCOMPARE(playedNames(log), QStringList({"minimal-on.wav"}));

        backend.toggle();
        QVERIFY(waitForFile(log, 2));
        if (backend.state() == Backend::Listening)
            QVERIFY(changes.wait(5000));
        if (backend.state() == Backend::Transcribing)
            QVERIFY(changes.wait(5000));
        QCoreApplication::processEvents();
        QCOMPARE(playedNames(log), QStringList({"minimal-on.wav", "minimal-off.wav"}));

        backend.cancel();
        backend.toggle();
        QCOMPARE(backend.state(), Backend::Listening);
        QVERIFY(waitForFile(log, 3));
        backend.cancel();
        QVERIFY(waitForFile(log, 4));
        QCoreApplication::processEvents();
        QCOMPARE(playedNames(log), QStringList({"minimal-on.wav", "minimal-off.wav", "minimal-on.wav", "minimal-off.wav"}));

        backend.dictate();
        QCOMPARE(backend.state(), Backend::Listening);
        QVERIFY(waitForFile(log, 5));
        backend.dictate();
        QVERIFY(waitForFile(log, 6));
        if (backend.state() == Backend::Listening)
            QVERIFY(changes.wait(5000));
        if (backend.state() == Backend::Transcribing)
            QVERIFY(changes.wait(5000));
        QCoreApplication::processEvents();
        QCOMPARE(playedNames(log), QStringList({
            "minimal-on.wav", "minimal-off.wav",
            "minimal-on.wav", "minimal-off.wav",
            "minimal-on.wav", "minimal-off.wav",
        }));

        const auto release = QDir::home().filePath("release.fifo");
        QCOMPARE(::mkfifo(QFile::encodeName(release), 0600), 0);
        QFile gate(release);
        QVERIFY(gate.open(QIODevice::ReadWrite | QIODevice::Unbuffered));
        QVERIFY(installTool("pw-record", "read -r line < \"$HOME/release.fifo\"\nprintf 0000"));
        backend.cancel();
        backend.toggle();
        QCOMPARE(backend.state(), Backend::Listening);
        QVERIFY(waitForFile(log, 7));
        QCOMPARE(gate.write("go\n"), 3);
        QVERIFY(waitForFile(log, 8));
        if (backend.state() == Backend::Listening)
            QVERIFY(changes.wait(5000));
        if (backend.state() == Backend::Transcribing)
            QVERIFY(changes.wait(5000));
        QCoreApplication::processEvents();
        QCOMPARE(playedNames(log), QStringList({
            "minimal-on.wav", "minimal-off.wav",
            "minimal-on.wav", "minimal-off.wav",
            "minimal-on.wav", "minimal-off.wav",
            "minimal-on.wav", "minimal-off.wav",
        }));
    }

    void backendMissingHexOrRecorderPlaysNoCues() {
        const auto log = QDir::home().filePath("missing.jsonl");
        QVERIFY(installLoggingPlayer(log));

        Backend backend;
        backend.toggle();
        QCOMPARE(backend.state(), Backend::Result);
        QCoreApplication::processEvents();
        QVERIFY(readLog(log).isEmpty());

        QVERIFY(installTool("hex", "exit 0"));
        backend.cancel();
        backend.toggle();
        QCoreApplication::processEvents();
        QVERIFY(readLog(log).isEmpty());
    }

    void backendStandbyNeverPlaysChimes() {
        const auto log = QDir::home().filePath("standby.jsonl");
        const auto standbyReady = QDir::home().filePath("standby.ready");
        QVERIFY(installLoggingPlayer(log));
        QVERIFY(installTool("hex", "echo '{\"status\":\"transcript\",\"text\":\"\"}'"));
        const QByteArray recorderScript = QByteArray(R"PY(
import os, signal
open(")PY") + standbyReady.toUtf8() + QByteArray(R"PY(", "wb").close()
signal.pause()
)PY");
        QVERIFY(installPythonTool("pw-record", recorderScript));

        Backend backend;
        QVERIFY(backend.preferences()->setValue("setupComplete", true));
        QVERIFY(backend.preferences()->setValue("turnOffMicWhenIdle", false));
        QVERIFY(waitForFile(standbyReady));
        QCoreApplication::processEvents();
        QVERIFY(readLog(log).isEmpty());

        QVERIFY(backend.preferences()->setValue("turnOffMicWhenIdle", true));
        QCoreApplication::processEvents();
        QVERIFY(readLog(log).isEmpty());

        QVERIFY(QFile::remove(standbyReady));
        QVERIFY(backend.preferences()->setValue("turnOffMicWhenIdle", false));
        QVERIFY(waitForFile(standbyReady));
        QCoreApplication::processEvents();
        QVERIFY(readLog(log).isEmpty());

        backend.toggle();
        QCOMPARE(backend.state(), Backend::Listening);
        QVERIFY(waitForFile(log, 1));
        QCOMPARE(playedNames(log), QStringList({"minimal-on.wav"}));

        backend.cancel();
        QVERIFY(waitForFile(log, 2));
        QCoreApplication::processEvents();
        QCOMPARE(playedNames(log), QStringList({"minimal-on.wav", "minimal-off.wav"}));
    }

    void backendContinuousListeningPlaysOnceOnStartAndOnceOnStop() {
        const auto log = QDir::home().filePath("continuous.jsonl");
        const auto hexCount = QDir::home().filePath("hex.count");
        QVERIFY(installLoggingPlayer(log));
        const QByteArray recorderScript = R"PY(
import os, signal, struct, sys

def loud(samples, amp):
    return b"".join(struct.pack("<h", amp if i % 2 == 0 else -amp) for i in range(samples))

chunk = loud(6400, 12000) + b"\x00" * 32000
os.write(1, chunk + chunk)
signal.pause()
)PY";
        QVERIFY(installPythonTool("pw-record", recorderScript));
        const QByteArray hexScript = QByteArray(R"PY(
import sys
with open(")PY") + hexCount.toUtf8() + QByteArray(R"PY(", "a", encoding="utf-8") as fh:
    fh.write("x\n")
print('{"status":"transcript","text":"um"}')
)PY");
        QVERIFY(installPythonTool("hex", hexScript));

        Backend backend;
        QVERIFY(backend.preferences()->setValue("continuousListening", true));
        QVERIFY(backend.preferences()->setValue("talkMode", "toggle"));
        QVERIFY(backend.preferences()->setValue("localRouting", true));

        backend.toggle();
        QVERIFY(backend.continuous());
        QVERIFY(waitForFile(log, 1));
        QCOMPARE(playedNames(log), QStringList({"minimal-on.wav"}));

        QVERIFY(waitForFile(hexCount, 2));
        QCoreApplication::processEvents();
        QCOMPARE(playedNames(log), QStringList({"minimal-on.wav"}));

        QSignalSpy changes(&backend, &Backend::changed);
        backend.toggle();
        QVERIFY(waitForFile(log, 2));
        while (backend.continuous())
            QVERIFY(changes.wait(5000));
        QCoreApplication::processEvents();
        QCOMPARE(playedNames(log), QStringList({"minimal-on.wav", "minimal-off.wav"}));

        backend.toggle();
        QVERIFY(backend.continuous());
        QVERIFY(waitForFile(log, 3));
        backend.cancel();
        QVERIFY(!backend.continuous());
        QVERIFY(waitForFile(log, 4));
        QCoreApplication::processEvents();
        QCOMPARE(playedNames(log), QStringList({"minimal-on.wav", "minimal-off.wav", "minimal-on.wav", "minimal-off.wav"}));
    }

    void backendMeetingsConfirmationsAndEarlyQuestionsPlayNoCues() {
        const auto log = QDir::home().filePath("no_cues.jsonl");
        QVERIFY(installLoggingPlayer(log));
        QVERIFY(installTool("hex", "echo '{\"status\":\"transcript\",\"text\":\"\"}'"));
        QVERIFY(installTool("pw-record", "exec /usr/bin/cat"));

        Backend backend;
        QVERIFY(backend.preferences()->setValue("meetingsEnabled", true));
        QVERIFY(backend.meeting()->start("Sync"));
        QVERIFY(backend.meeting()->active());
        backend.meeting()->ask("suggest");
        backend.meeting()->stop();
        QCoreApplication::processEvents();
        QVERIFY(readLog(log).isEmpty());

        backend.assistant()->beginLocal("Help with setup");
        backend.actions()->begin("Help with setup");
        bool replied = false;
        backend.actions()->run("ask_user", {{"question", "Which option?"}, {"choices", QJsonArray{"A", "B"}}},
                               [&](const QJsonObject &) { replied = true; });
        QVERIFY(backend.actions()->needsAnswer());
        QCoreApplication::processEvents();
        QVERIFY(readLog(log).isEmpty());
        backend.actions()->answer("A");
        QVERIFY(replied);
        backend.assistant()->stop();

        backend.edit();
        backend.submit("open Cromio");
        QSignalSpy changes(&backend, &Backend::changed);
        if (backend.routing())
            QVERIFY(changes.wait(5000));
        QCOMPARE(backend.state(), Backend::Choosing);
        QCoreApplication::processEvents();
        QVERIFY(readLog(log).isEmpty());
        backend.cancel();
    }

    void backendSleepSilencesListeningWithoutStoppedCue() {
        const auto log = QDir::home().filePath("sleep.jsonl");
        QVERIFY(installLoggingPlayer(log));
        QVERIFY(installTool("hex", "exit 0"));
        QVERIFY(installTool("pw-record", "exec /usr/bin/cat"));

        Backend backend;
        backend.toggle();
        QCOMPARE(backend.state(), Backend::Listening);
        QVERIFY(waitForFile(log, 1));
        QCOMPARE(playedNames(log), QStringList({"minimal-on.wav"}));

        QVERIFY(QMetaObject::invokeMethod(&backend, "prepareForSleep", Qt::DirectConnection, Q_ARG(bool, true)));
        QCOMPARE(backend.state(), Backend::Idle);
        QCoreApplication::processEvents();
        QCOMPARE(playedNames(log), QStringList({"minimal-on.wav"}));
    }
};

int main(int argc, char **argv) {
    QTemporaryDir home;
    if (!home.isValid())
        return 1;
    for (auto key : {"HOME", "XDG_DATA_HOME", "XDG_DATA_DIRS", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"})
        qputenv(key, home.path().toUtf8());
    qputenv("PATH", home.filePath("bin").toUtf8());
    qunsetenv("HYPRLAND_INSTANCE_SIGNATURE");
    qunsetenv("QT_QPA_PLATFORMTHEME");
    qputenv("GIO_USE_VFS", "local");
    qunsetenv("DBUS_SESSION_BUS_ADDRESS");
    QApplication app(argc, argv);
    ChimesTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "chimes_test.moc"
