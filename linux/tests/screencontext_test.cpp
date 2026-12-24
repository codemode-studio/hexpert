#include "helperprocess.h"
#include "actions.h"
#include "apps.h"
#include "desktop.h"
#include "habits.h"
#include "screencontext.h"
#include "settings.h"

#include <QCoreApplication>
#include <QDir>
#include <QSignalSpy>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <cstdio>
#include <sys/stat.h>

namespace {

bool writeFile(const QString &path, const QByteArray &data, mode_t mode = 0644) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    if (f.write(data) != data.size())
        return false;
    f.close();
    return ::chmod(QFile::encodeName(path).constData(), mode) == 0;
}

QByteArray readFile(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray{};
}

bool copyExecutable(const QString &src, const QString &dst) {
    if (!QDir().mkpath(QFileInfo(dst).absolutePath()))
        return false;
    QFile::remove(dst);
    if (!QFile::copy(src, dst))
        return false;
    return ::chmod(QFile::encodeName(dst).constData(), 0755) == 0;
}

QJsonObject sampleWindow(qint64 pid, const QString &cls, const QString &title,
                         const QString &address, const QString &stableId = {}, int focusId = 0) {
    QJsonObject win{
        {"address", address},
        {"pid", pid},
        {"class", cls},
        {"initialClass", cls},
        {"title", title},
        {"initialTitle", title},
        {"mapped", true},
        {"hidden", false},
        {"xwayland", false},
        {"acceptsInput", true},
        {"focusHistoryID", focusId},
    };
    if (!stableId.isEmpty())
        win.insert(QStringLiteral("stableId"), stableId);
    return win;
}

int runTestWorker(int resultFd) {
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly))
        return 1;
    const auto raw = input.readLine(512 * 1024);
    if (!raw.endsWith('\n'))
        return 1;
    const auto req = QJsonDocument::fromJson(raw).object();
    const auto logPath = qEnvironmentVariable("HEXPERT_TEST_WORKER_LOG");
    if (!logPath.isEmpty()) {
        QFile log(logPath);
        if (log.open(QIODevice::WriteOnly | QIODevice::Append)) {
            log.write(QJsonDocument(req).toJson(QJsonDocument::Compact) + '\n');
            log.close();
        }
    }
    const auto mode = QString::fromUtf8(readFile(qEnvironmentVariable("HEXPERT_TEST_WORKER_MODE"))).trimmed();
    const auto win = req[QStringLiteral("window")].toObject();
    QJsonObject summary{
        {"window_id", win[QStringLiteral("window_id")]},
        {"app", win[QStringLiteral("app")]},
        {"title", win[QStringLiteral("title")].toString().left(256)},
        {"active", true},
    };
    if (!win[QStringLiteral("desktopId")].toString().isEmpty())
        summary.insert(QStringLiteral("app_id"), win[QStringLiteral("desktopId")]);

    QJsonObject reply;
    if (mode == QStringLiteral("basic")) {
        reply = {
            {"ok", true},
            {"window", summary},
            {"controls", QJsonArray{QJsonObject{{"visible", true}, {"name", "Save"}}}},
            {"text", QStringLiteral("Header Line\nheader line\nBody") + QChar(7) + QStringLiteral("Text\nFooter Line")},
        };
    } else if (mode == QStringLiteral("long")) {
        QStringList lines{QStringLiteral("Top Heading")};
        for (int i = 0; i < 25; ++i)
            lines.append(QStringLiteral("Middle item %1 %2").arg(i).arg(QString(35, QLatin1Char('a'))));
        lines.append(QStringLiteral("Bottom Composer"));
        reply = {{"ok", true}, {"window", summary}, {"text", lines.join(QLatin1Char('\n'))}};
    } else if (mode == QStringLiteral("surrogate")) {
        reply = {
            {"ok", true},
            {"window", summary},
            {"text", QString(599, QLatin1Char('A')) + QString::fromUtf8("\xF0\x9F\x98\x80") + QStringLiteral("tail")},
        };
    } else if (mode == QStringLiteral("controls_only")) {
        reply = {
            {"ok", true},
            {"window", summary},
            {"text", QStringLiteral("  \n ")},
            {"controls", QJsonArray{
                QJsonObject{{"name", "Hidden Action"}, {"visible", false}},
                QJsonObject{{"name", "Compose"}, {"visible", true}},
                QJsonObject{{"name", "Send"}, {"visible", true}},
                QJsonObject{{"name", "compose"}, {"visible", true}},
            }},
        };
    } else if (mode == QStringLiteral("password_error")) {
        reply = {{"error", "Password or masked field is focused."}};
    } else if (mode == QStringLiteral("wrong_window")) {
        auto tampered = summary;
        tampered.insert(QStringLiteral("window_id"), QStringLiteral("tampered-id"));
        reply = {{"ok", true}, {"window", tampered}, {"text", "Should never leak"}};
    } else {
        reply = {{"error", "Unavailable"}};
    }
    QFile result;
    return result.open(resultFd, QIODevice::WriteOnly) && result.write(QJsonDocument(reply).toJson(QJsonDocument::Compact)) > 0 ? 0 : 1;
}

const QByteArray kFakeHyprctl = R"SH(#!/bin/sh
if [ "$1" = "eval" ]; then
    printf 'ok\n'
    exit 0
fi
if [ "$1" = "-j" ] && [ "$2" = "binds" ]; then
    printf '[]\n'
    exit 0
fi
if [ "$1" = "-j" ] && [ "$2" = "clients" ]; then
    cat "$HEXPERT_TEST_CLIENTS"
    exit 0
fi
if [ "$1" = "-j" ] && [ "$2" = "activewindow" ]; then
    cat "$HEXPERT_TEST_ACTIVE"
    exit 0
fi
exit 1
)SH";

}

class ScreenContextTest : public QObject {
    Q_OBJECT

private:
    QTemporaryDir m_dir;
    QString m_clientsPath;
    QString m_activePath;
    QString m_workerModePath;
    QString m_workerLogPath;
    QProcess m_notesProc1;
    QProcess m_notesProc2;
    QProcess m_browserProc;
    QProcess m_termProc;

    void setDesktopState(const QJsonArray &clients, const QJsonObject &active) {
        QVERIFY(writeFile(m_clientsPath, QJsonDocument(clients).toJson(QJsonDocument::Compact), 0644));
        QVERIFY(writeFile(m_activePath, QJsonDocument(active).toJson(QJsonDocument::Compact), 0644));
    }

    void setWorkerMode(const QByteArray &mode) {
        QVERIFY(writeFile(m_workerModePath, mode, 0644));
    }

private slots:
    void initTestCase() {
        const auto catBin = QStandardPaths::findExecutable(QStringLiteral("cat"));
        QVERIFY(!catBin.isEmpty());
        QVERIFY(m_dir.isValid());

        const auto binDir = m_dir.filePath(QStringLiteral("bin"));
        const auto appsDir = m_dir.filePath(QStringLiteral("data/applications"));
        m_clientsPath = m_dir.filePath(QStringLiteral("clients.json"));
        m_activePath = m_dir.filePath(QStringLiteral("active.json"));
        m_workerModePath = m_dir.filePath(QStringLiteral("worker.mode"));
        m_workerLogPath = m_dir.filePath(QStringLiteral("worker.log"));

        const auto notesBin = binDir + QStringLiteral("/example-notes");
        const auto browserBin = binDir + QStringLiteral("/example-browser");
        const auto termBin = binDir + QStringLiteral("/alacritty");
        QVERIFY(copyExecutable(catBin, notesBin));
        QVERIFY(copyExecutable(catBin, browserBin));
        QVERIFY(copyExecutable(catBin, termBin));
        QVERIFY(writeFile(binDir + QStringLiteral("/hyprctl"), kFakeHyprctl, 0755));

        auto writeDesktop = [&](const QString &file, const QString &body) {
            return writeFile(appsDir + QLatin1Char('/') + file,
                             (QStringLiteral("[Desktop Entry]\nType=Application\n") + body).toUtf8(), 0644);
        };
        QVERIFY(writeDesktop(QStringLiteral("org.example.Notes.desktop"),
                             QStringLiteral("Name=Example Notes\nExec=%1\nStartupWMClass=ExampleNotes\n").arg(notesBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.Browser.desktop"),
                             QStringLiteral("Name=Example Browser\nExec=%1\nStartupWMClass=ExampleBrowser\n").arg(browserBin)));
        QVERIFY(writeDesktop(QStringLiteral("Alacritty.desktop"),
                             QStringLiteral("Name=Alacritty\nExec=%1\nCategories=System;TerminalEmulator;\n").arg(termBin)));

        m_notesProc1.start(notesBin);
        m_notesProc2.start(notesBin);
        m_browserProc.start(browserBin);
        m_termProc.start(termBin);
        QVERIFY(running(m_notesProc1));
        QVERIFY(running(m_notesProc2));
        QVERIFY(running(m_browserProc));
        QVERIFY(running(m_termProc));

        qputenv("XDG_CONFIG_HOME", m_dir.filePath(QStringLiteral("config")).toUtf8());
        qputenv("XDG_DATA_HOME", m_dir.filePath(QStringLiteral("datahome")).toUtf8());
        qputenv("XDG_DATA_DIRS", m_dir.filePath(QStringLiteral("data")).toUtf8());
        qputenv("XDG_CACHE_HOME", m_dir.filePath(QStringLiteral("cache")).toUtf8());
        qputenv("PATH", (binDir + QLatin1Char(':') + qEnvironmentVariable("PATH")).toUtf8());
        qputenv("HYPRLAND_INSTANCE_SIGNATURE", "test-instance");
        qputenv("HEXPERT_TEST_CLIENTS", m_clientsPath.toUtf8());
        qputenv("HEXPERT_TEST_ACTIVE", m_activePath.toUtf8());
        qputenv("HEXPERT_TEST_WORKER_MODE", m_workerModePath.toUtf8());
        qputenv("HEXPERT_TEST_WORKER_LOG", m_workerLogPath.toUtf8());
    }

    void cleanupTestCase() {
        for (auto *p : {&m_notesProc1, &m_notesProc2, &m_browserProc, &m_termProc}) {
            p->kill();
            p->waitForFinished(2000);
        }
    }

    void gatesAndPopulatesMetadataWithoutOtherKeys() {
        QDir(m_dir.filePath(QStringLiteral("config"))).removeRecursively();
        const auto longTitle = QStringLiteral("Planning\t\nDraft ") + QString(144, QLatin1Char('x'))
            + QString::fromUtf8("\xF0\x9F\x98\x80") + QStringLiteral("tail");
        const auto notesWin = sampleWindow(m_notesProc1.processId(), QStringLiteral("ExampleNotes"), longTitle, QStringLiteral("0x1001"), {}, 0);
        const auto atlasWin = sampleWindow(m_browserProc.processId(), QStringLiteral("ExampleBrowser"),
                                           QStringLiteral("Timeline — Project Atlas"), QStringLiteral("0x1002"), {}, 1);
        const auto docsWin = sampleWindow(m_browserProc.processId(), QStringLiteral("ExampleBrowser"),
                                          QStringLiteral("Project Atlas Docs"), QStringLiteral("0x1003"), {}, 2);
        const auto cafeWin = sampleWindow(m_browserProc.processId(), QStringLiteral("ExampleBrowser"),
                                          QStringLiteral("Menu · Café"), QStringLiteral("0x1004"), {}, 3);
        const auto secretWin = sampleWindow(m_notesProc1.processId(), QStringLiteral("ExampleNotes"),
                                            QStringLiteral("Enter Password"), QStringLiteral("0x1005"), {}, 4);
        const auto termWin = sampleWindow(m_termProc.processId(), QStringLiteral("Alacritty"),
                                          QStringLiteral("Shell"), QStringLiteral("0x1006"), {}, 5);
        setDesktopState({notesWin, atlasWin, docsWin, cafeWin, secretWin, termWin}, notesWin);

        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        ScreenContext context(settings, actions);

        QVERIFY(settings.save({
            {"privateMode", false},
            {"localRouting", true},
            {"computerUse", QJsonObject{{"enabled", true}, {"autonomy", "supervised"},
                                        {"allowedApps", QJsonArray{"org.example.Notes.desktop"}},
                                        {"allowInteraction", true}}},
        }));

        {
            const Apps apps;
            QJsonObject params{{"text", "hi"}};
            context.addTo(params, apps);
            QCOMPARE(params.keys(), QStringList{"text"});
            QVERIFY(context.matchingWindow(QStringLiteral("Project Atlas"), apps).isEmpty());
        }

        QVERIFY(desktop.configure(true));
        QVERIFY(desktop.canInterrupt());
        QVERIFY(actions.canDrive());

        {
            const Apps apps;
            QJsonObject params{{"text", "hi"}};
            context.addTo(params, apps);
            QCOMPARE(params[QStringLiteral("focusedApp")].toString(), QStringLiteral("Example Notes"));
            const auto title = params[QStringLiteral("windowTitle")].toString();
            QVERIFY(title.startsWith(QStringLiteral("Planning Draft ")));
            QCOMPARE(title.size(), 159);
            QVERIFY(!title.at(title.size() - 1).isHighSurrogate());
            QVERIFY(!params.contains(QStringLiteral("checkWindow")));
            QVERIFY(!params.contains(QStringLiteral("screenText")));
            QVERIFY(!params.contains(QStringLiteral("computerUseAllowed")));
            QVERIFY(!params.contains(QStringLiteral("macIntegrations")));
            QVERIFY(!params.contains(QStringLiteral("batchApps")));
            QVERIFY(!params.contains(QStringLiteral("awaitingAnswer")));
            QVERIFY(context.matchingWindow(QStringLiteral("Project Atlas"), apps).isEmpty());
        }

        setDesktopState({notesWin, atlasWin, docsWin, cafeWin, secretWin, termWin}, atlasWin);
        {
            const Apps apps;
            QJsonObject params{{"text", "hi"}};
            context.addTo(params, apps);
            QCOMPARE(params.keys(), QStringList{"text"});
        }

        QVERIFY(settings.save({{"computerUse", QJsonObject{{"autonomy", "autonomous"}}}}));
        {
            const Apps apps;
            QJsonObject params{{"text", "go to atlas"}};
            context.addTo(params, apps);
            QCOMPARE(params[QStringLiteral("focusedApp")].toString(), QStringLiteral("Example Browser"));
            QCOMPARE(params[QStringLiteral("windowTitle")].toString(), QStringLiteral("Timeline — Project Atlas"));
            QCOMPARE(params[QStringLiteral("checkWindow")].toBool(), true);
            QVERIFY(!context.matchingWindow(QStringLiteral("Project Atlas"), apps).isEmpty());
            QVERIFY(!context.matchingWindow(QStringLiteral("projectatlas"), apps).isEmpty());
            QVERIFY(!context.matchingWindow(QStringLiteral("Cafe"), apps).isEmpty());
            QVERIFY(!context.matchingWindow(QStringLiteral("Example Notes"), apps).isEmpty());
            QVERIFY(context.matchingWindow(QStringLiteral("Example Browser"), apps).isEmpty());
            QVERIFY(context.matchingWindow(QStringLiteral("Atlas"), apps).isEmpty());
            QVERIFY(context.matchingWindow(QStringLiteral("Shell"), apps).isEmpty());
            QVERIFY(context.matchingWindow(QStringLiteral("Alacritty"), apps).isEmpty());
            QVERIFY(context.matchingWindow(QStringLiteral("Enter Password"), apps).isEmpty());
            QVERIFY(context.matchingWindow(QStringLiteral("   "), apps).isEmpty());
        }

        const auto dupAtlas = sampleWindow(m_notesProc1.processId(), QStringLiteral("ExampleNotes"),
                                           QStringLiteral("Inbox | Project Atlas"), QStringLiteral("0x1007"), {}, 6);
        setDesktopState({notesWin, atlasWin, dupAtlas, termWin}, termWin);
        {
            const Apps apps;
            QJsonObject params{{"text", "switch"}};
            context.addTo(params, apps);
            QCOMPARE(params[QStringLiteral("checkWindow")].toBool(), true);
            QVERIFY(!params.contains(QStringLiteral("focusedApp")));
            QVERIFY(!params.contains(QStringLiteral("windowTitle")));
            QVERIFY(!params.contains(QStringLiteral("screenText")));
            QVERIFY(context.matchingWindow(QStringLiteral("Project Atlas"), apps).isEmpty());
        }

        setDesktopState({notesWin, atlasWin}, notesWin);
        QVERIFY(settings.save({{"privateMode", true}}));
        {
            const Apps apps;
            QJsonObject params{{"text", "hi"}};
            context.addTo(params, apps);
            QCOMPARE(params.keys(), QStringList{"text"});
            QVERIFY(context.matchingWindow(QStringLiteral("Project Atlas"), apps).isEmpty());
        }

        QVERIFY(settings.save({{"privateMode", false}, {"localRouting", false}}));
        {
            const Apps apps;
            QJsonObject params{{"text", "hi"}};
            context.addTo(params, apps);
            QCOMPARE(params.keys(), QStringList{"text"});
            QVERIFY(context.matchingWindow(QStringLiteral("Project Atlas"), apps).isEmpty());
        }

        QVERIFY(settings.save({{"localRouting", true}, {"computerUse", QJsonObject{{"allowInteraction", false}}}}));
        {
            const Apps apps;
            QJsonObject params{{"text", "hi"}};
            context.addTo(params, apps);
            QCOMPARE(params.keys(), QStringList{"text"});
            QVERIFY(context.matchingWindow(QStringLiteral("Project Atlas"), apps).isEmpty());
        }
    }

    void prefetchSummarizesValidatesAndInvalidates() {
        QDir(m_dir.filePath(QStringLiteral("config"))).removeRecursively();
        QFile::remove(m_workerLogPath);

        const auto notesWin = sampleWindow(m_notesProc1.processId(), QStringLiteral("ExampleNotes"),
                                           QStringLiteral("Draft 1"), QStringLiteral("0x1001"), QStringLiteral("win-a"), 0);
        const auto atlasWin = sampleWindow(m_browserProc.processId(), QStringLiteral("ExampleBrowser"),
                                           QStringLiteral("Timeline — Project Atlas"), QStringLiteral("0x1002"), QStringLiteral("win-b"), 1);
        setDesktopState({notesWin, atlasWin}, notesWin);
        setWorkerMode("basic");

        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        ScreenContext context(settings, actions);

        QVERIFY(settings.save({
            {"privateMode", false},
            {"localRouting", true},
            {"computerUse", QJsonObject{{"enabled", true}, {"autonomy", "autonomous"}, {"allowInteraction", true}}},
        }));
        QVERIFY(desktop.configure(true));

        auto *job = context.findChild<ActionJob *>();
        QVERIFY(job);
        QSignalSpy read(job, &ActionJob::finished);

        context.prepare();
        QVERIFY(read.wait());
        {
            const Apps apps;
            QJsonObject params;
            context.addTo(params, apps);
            QCOMPARE(params[QStringLiteral("focusedApp")].toString(), QStringLiteral("Example Notes"));
            QCOMPARE(params[QStringLiteral("windowTitle")].toString(), QStringLiteral("Draft 1"));
            QCOMPARE(params[QStringLiteral("screenText")].toString(), QStringLiteral("Save | Header Line | Body Text | Footer Line"));
            QCOMPARE(params[QStringLiteral("checkWindow")].toBool(), true);
        }

        const auto logged = readFile(m_workerLogPath).trimmed().split('\n');
        QCOMPARE(logged.size(), 1);
        const auto req = QJsonDocument::fromJson(logged.first()).object();
        QCOMPARE(req[QStringLiteral("tool")].toString(), QStringLiteral("computer_read"));
        QCOMPARE(req[QStringLiteral("arguments")].toObject()[QStringLiteral("max_controls")].toInt(), 32);
        QCOMPARE(req[QStringLiteral("arguments")].toObject()[QStringLiteral("max_text")].toInt(), 2400);


        auto retitled = notesWin;
        retitled["title"] = "* Draft 1 — 2 unread messages";
        setDesktopState({retitled, atlasWin}, retitled);
        {
            QJsonObject params;
            context.addTo(params, Apps{});
            QCOMPARE(params["windowTitle"], retitled["title"]);
            QCOMPARE(params["screenText"].toString(), "Save | Header Line | Body Text | Footer Line");
        }
        retitled[QStringLiteral("title")] = QStringLiteral("Draft 2");
        setDesktopState({retitled, atlasWin}, retitled);
        {
            const Apps apps;
            QJsonObject params;
            context.addTo(params, apps);
            QCOMPARE(params[QStringLiteral("windowTitle")].toString(), QStringLiteral("Draft 2"));
            QVERIFY(!params.contains(QStringLiteral("screenText")));
        }

        setDesktopState({notesWin, atlasWin}, notesWin);
        {
            const Apps apps;
            QJsonObject params;
            context.addTo(params, apps);
            QVERIFY(!params.contains(QStringLiteral("screenText")));
        }

        setWorkerMode("long");
        context.prepare();
        QVERIFY(read.wait());
        {
            const Apps apps;
            QJsonObject params;
            context.addTo(params, apps);
            const auto text = params[QStringLiteral("screenText")].toString();
            QVERIFY(text.size() <= 600);
            QVERIFY(text.contains(QStringLiteral("Top Heading")));
            QVERIFY(text.contains(QStringLiteral(" … ")));
            QVERIFY(text.contains(QStringLiteral("Bottom Composer")));
        }

        const auto restarted = sampleWindow(m_notesProc2.processId(), QStringLiteral("ExampleNotes"),
                                            QStringLiteral("Draft 1"), QStringLiteral("0x1001"), QStringLiteral("win-a"), 0);
        setDesktopState({restarted, atlasWin}, restarted);
        {
            const Apps apps;
            QJsonObject params;
            context.addTo(params, apps);
            QVERIFY(!params.contains(QStringLiteral("screenText")));
        }

        setDesktopState({notesWin, atlasWin}, notesWin);
        setWorkerMode("surrogate");
        context.prepare();
        QVERIFY(read.wait());
        {
            const Apps apps;
            QJsonObject params;
            context.addTo(params, apps);
            const auto text = params[QStringLiteral("screenText")].toString();
            QCOMPARE(text.size(), 599);
            QVERIFY(!text.at(text.size() - 1).isHighSurrogate());
        }

        auto changedStable = notesWin;
        changedStable[QStringLiteral("stableId")] = QStringLiteral("win-a-new");
        setDesktopState({changedStable, atlasWin}, changedStable);
        {
            const Apps apps;
            QJsonObject params;
            context.addTo(params, apps);
            QVERIFY(!params.contains(QStringLiteral("screenText")));
        }

        setDesktopState({notesWin, atlasWin}, notesWin);
        setWorkerMode("controls_only");
        context.prepare();
        QVERIFY(read.wait());
        {
            const Apps apps;
            QJsonObject params;
            context.addTo(params, apps);
            QCOMPARE(params[QStringLiteral("screenText")].toString(), QStringLiteral("Compose | Send"));
        }

        setWorkerMode("password_error");
        context.clear();
        context.prepare();
        QVERIFY(read.wait());
        {
            const Apps apps;
            QJsonObject params;
            context.addTo(params, apps);
            QVERIFY(!params.contains(QStringLiteral("screenText")));
        }

        setWorkerMode("wrong_window");
        context.prepare();
        QVERIFY(read.wait());
        {
            const Apps apps;
            QJsonObject params;
            context.addTo(params, apps);
            QVERIFY(!params.contains(QStringLiteral("screenText")));
        }

        setWorkerMode("basic");
        context.prepare();
        context.clear();
        context.prepare();
        QVERIFY(read.wait());
        QVERIFY(settings.save({{"privateMode", true}}));
        QVERIFY(settings.save({{"privateMode", false}}));
        {
            const Apps apps;
            QJsonObject params;
            context.addTo(params, apps);
            QVERIFY(!params.contains(QStringLiteral("screenText")));
        }
    }
};

int main(int argc, char **argv) {
    if (argc > 2 && QString::fromLatin1(argv[1]) == QStringLiteral("--action-worker"))
        return runTestWorker(atoi(argv[2]));
    QCoreApplication app(argc, argv);
    ScreenContextTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "screencontext_test.moc"
