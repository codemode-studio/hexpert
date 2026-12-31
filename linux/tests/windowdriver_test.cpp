#include "helperprocess.h"
#include "apps.h"
#include "localworkflow.h"
#include "router.h"
#include "settings.h"
#include "desktop.h"
#include "windowdriver.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <sys/stat.h>
#include <unistd.h>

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

bool copyExecutable(const QString &src, const QString &dst) {
    if (!QDir().mkpath(QFileInfo(dst).absolutePath()))
        return false;
    QFile::remove(dst);
    if (!QFile::copy(src, dst))
        return false;
    return ::chmod(QFile::encodeName(dst).constData(), 0755) == 0;
}

struct ScopedEnv {
    struct Saved {
        QByteArray key;
        bool hadValue = false;
        QByteArray value;
    };
    QList<Saved> saved;

    void set(const char *key, const QByteArray &value) {
        remember(key);
        qputenv(key, value);
    }

    void unset(const char *key) {
        remember(key);
        qunsetenv(key);
    }

    void remember(const char *key) {
        const QByteArray k(key);
        for (const auto &s : saved) {
            if (s.key == k)
                return;
        }
        const bool exists = qEnvironmentVariableIsSet(key);
        saved.append({k, exists, exists ? qgetenv(key) : QByteArray{}});
    }

    ~ScopedEnv() {
        for (int i = saved.size() - 1; i >= 0; --i) {
            if (saved[i].hadValue)
                qputenv(saved[i].key.constData(), saved[i].value);
            else
                qunsetenv(saved[i].key.constData());
        }
    }
};

QJsonObject makeDesktopEntryMap(const QJsonArray &arr) {
    QJsonObject map;
    for (const auto &item : arr) {
        const auto obj = item.toObject();
        map.insert(obj[QStringLiteral("id")].toString(), obj);
    }
    return map;
}

} // namespace

class WindowDriverTest : public QObject {
    Q_OBJECT

    ScopedEnv m_baseEnv;

private:
    static QJsonObject sampleWindow(qint64 pid, const QString &cls = QStringLiteral("example.app"),
                                    const QString &title = QStringLiteral("Example Document"),
                                    const QString &address = QStringLiteral("0x55a605f68c30")) {
        return {
            {"address", address},
            {"pid", pid},
            {"class", cls},
            {"initialClass", cls},
            {"title", title},
            {"mapped", true},
            {"hidden", false},
            {"xwayland", false},
            {"acceptsInput", true},
        };
    }

private slots:
    void initTestCase() {
        m_baseEnv.unset("HYPRLAND_INSTANCE_SIGNATURE");
        m_baseEnv.unset("WAYLAND_DISPLAY");
    }

    void rejectsUnsupportedTools() {
        const auto res = WindowDriver::perform(sampleWindow(12345), QStringLiteral("computer_exec"), {});
        QVERIFY(res.contains(QStringLiteral("error")));
        QVERIFY(!res.value(QStringLiteral("ok")).toBool());
    }

    void rejectsMalformedOrSelfWindows() {
        auto badAddr = sampleWindow(12345);
        badAddr[QStringLiteral("address")] = QStringLiteral("not-an-address");
        QVERIFY(WindowDriver::perform(badAddr, QStringLiteral("computer_read"), {}).contains(QStringLiteral("error")));

        auto badPid = sampleWindow(1);
        QVERIFY(WindowDriver::perform(badPid, QStringLiteral("computer_read"), {}).contains(QStringLiteral("error")));

        auto emptyClass = sampleWindow(12345, QString{});
        QVERIFY(WindowDriver::perform(emptyClass, QStringLiteral("computer_read"), {}).contains(QStringLiteral("error")));
        QVERIFY(!WindowDriver::isSafeWindowMetadata(emptyClass));
        QVERIFY(WindowDriver::isSafeWindowMetadata(emptyClass, nullptr, true));
        QVERIFY(!WindowDriver::isSafeWindowMetadata(sampleWindow(12345, QString{}, QStringLiteral("KeePassXC")), nullptr, true));

        auto noTitle = sampleWindow(12345);
        noTitle.remove(QStringLiteral("title"));
        QVERIFY(WindowDriver::perform(noTitle, QStringLiteral("computer_read"), {}).contains(QStringLiteral("error")));

        auto nonStringTitle = sampleWindow(12345);
        nonStringTitle[QStringLiteral("title")] = 42;
        QVERIFY(WindowDriver::perform(nonStringTitle, QStringLiteral("computer_read"), {}).contains(QStringLiteral("error")));

        auto floatPid = sampleWindow(12345);
        floatPid[QStringLiteral("pid")] = 12345.5;
        QVERIFY(WindowDriver::perform(floatPid, QStringLiteral("computer_read"), {}).contains(QStringLiteral("error")));

        auto mismatchedStable = sampleWindow(12345);
        mismatchedStable[QStringLiteral("stableId")] = QStringLiteral("id-1");
        mismatchedStable[QStringLiteral("stable_id")] = QStringLiteral("id-2");
        QVERIFY(WindowDriver::perform(mismatchedStable, QStringLiteral("computer_read"), {}).contains(QStringLiteral("error")));

        auto selfWin = sampleWindow(static_cast<qint64>(::getpid()));
        QVERIFY(WindowDriver::perform(selfWin, QStringLiteral("computer_read"), {}).contains(QStringLiteral("error")));

        auto parentWin = sampleWindow(static_cast<qint64>(::getppid()));
        QVERIFY(WindowDriver::perform(parentWin, QStringLiteral("computer_read"), {}).contains(QStringLiteral("error")));
    }

    void rejectsProtectedSecurityAppsAndXWayland() {
        const QStringList blockedClasses = {
            QStringLiteral("Bitwarden"),
            QStringLiteral("org.keepassxc.KeePassXC"),
            QStringLiteral("1Password"),
            QStringLiteral("polkit-gnome-authentication-agent-1"),
            QStringLiteral("pinentry-gtk-2"),
            QStringLiteral("seahorse"),
            QStringLiteral("hexpert"),
            QStringLiteral("hyprlock"),
            QStringLiteral("wine64"),
        };
        for (const auto &cls : blockedClasses) {
            const auto res = WindowDriver::perform(sampleWindow(12345, cls, QStringLiteral("Main")),
                                                   QStringLiteral("computer_read"), {});
            QVERIFY2(res.contains(QStringLiteral("error")), qPrintable(cls));
            QVERIFY2(res[QStringLiteral("error")].toString().contains(QStringLiteral("Protected")),
                     qPrintable(cls + ": " + res[QStringLiteral("error")].toString()));
        }

        const auto secretTitle = WindowDriver::perform(
            sampleWindow(12345, QStringLiteral("org.example.App"), QStringLiteral("Enter Password")),
            QStringLiteral("computer_read"), {});
        QVERIFY(secretTitle[QStringLiteral("error")].toString().contains(QStringLiteral("Protected")));

        for (const auto *title : {"hexpert / Settings page", "Hexpert notes"}) {
            const auto project = sampleWindow(12345, QStringLiteral("org.example.App"), QString::fromLatin1(title));
            QVERIFY2(!Desktop::protectedWindow(project), title);
            QVERIFY2(!WindowDriver::perform(project, QStringLiteral("computer_read"), {})[QStringLiteral("error")]
                          .toString().contains(QStringLiteral("Protected")), title);
        }

        auto xwayland = sampleWindow(12345);
        xwayland[QStringLiteral("xwayland")] = true;
        const auto xwRes = WindowDriver::perform(xwayland, QStringLiteral("computer_read"), {});
        QVERIFY(xwRes[QStringLiteral("error")].toString().contains(QStringLiteral("XWayland")));

        auto missingXw = sampleWindow(12345);
        missingXw.remove(QStringLiteral("xwayland"));
        const auto missingXwRes = WindowDriver::perform(missingXw, QStringLiteral("computer_read"), {});
        QVERIFY(missingXwRes[QStringLiteral("error")].toString().contains(QStringLiteral("XWayland")));

        auto hidden = sampleWindow(12345);
        hidden[QStringLiteral("hidden")] = true;
        QVERIFY(WindowDriver::perform(hidden, QStringLiteral("computer_read"), {}).contains(QStringLiteral("error")));

        auto missingHidden = sampleWindow(12345);
        missingHidden.remove(QStringLiteral("hidden"));
        QVERIFY(WindowDriver::perform(missingHidden, QStringLiteral("computer_read"), {}).contains(QStringLiteral("error")));

        auto unmapped = sampleWindow(12345);
        unmapped[QStringLiteral("mapped")] = false;
        QVERIFY(WindowDriver::perform(unmapped, QStringLiteral("computer_read"), {}).contains(QStringLiteral("error")));

        auto missingMapped = sampleWindow(12345);
        missingMapped.remove(QStringLiteral("mapped"));
        QVERIFY(WindowDriver::perform(missingMapped, QStringLiteral("computer_read"), {}).contains(QStringLiteral("error")));

        auto invisible = sampleWindow(12345);
        invisible[QStringLiteral("visible")] = false;
        QVERIFY(WindowDriver::perform(invisible, QStringLiteral("computer_read"), {}).contains(QStringLiteral("error")));
    }

    void rejectsTerminalsWithoutFalsePositives() {
        const QStringList terminals = {
            QStringLiteral("Alacritty"),
            QStringLiteral("com.mitchellh.ghostty"),
            QStringLiteral("kitty"),
            QStringLiteral("foot"),
            QStringLiteral("org.wezfurlong.wezterm"),
            QStringLiteral("org.kde.konsole"),
            QStringLiteral("gnome-terminal-server"),
            QStringLiteral("st"),
        };
        for (const auto &cls : terminals) {
            const auto res = WindowDriver::perform(sampleWindow(12345, cls, QStringLiteral("Shell")),
                                                   QStringLiteral("computer_read"), {});
            QVERIFY2(res.contains(QStringLiteral("error")), qPrintable(cls));
            QVERIFY2(res[QStringLiteral("error")].toString().contains(QStringLiteral("Terminal")),
                     qPrintable(cls + ": " + res[QStringLiteral("error")].toString()));
        }

        // Non-terminal/non-protected words containing short substrings ("st", "foot", "su") must not hit blocklist.
        const QStringList benign = {
            QStringLiteral("Studio"),
            QStringLiteral("FootballStats"),
            QStringLiteral("SupportDesk"),
        };
        for (const auto &cls : benign) {
            const auto res = WindowDriver::perform(sampleWindow(99999999, cls, QStringLiteral("Notes")),
                                                   QStringLiteral("computer_read"), {});
            QVERIFY(res.contains(QStringLiteral("error")));
            QVERIFY2(!res[QStringLiteral("error")].toString().contains(QStringLiteral("Protected"))
                         && !res[QStringLiteral("error")].toString().contains(QStringLiteral("Terminal")),
                     qPrintable(cls + ": " + res[QStringLiteral("error")].toString()));
        }
    }

    void verifiesProcessExecutableAndStartTimePinning() {
        QProcess sleeper;
        sleeper.start(QStringLiteral("/usr/bin/cat"));
        QVERIFY(running(sleeper));
        const auto cleanupSleeper = qScopeGuard([&] {
            sleeper.kill();
            sleeper.waitForFinished(2000);
        });
        const qint64 pid = sleeper.processId();
        QVERIFY(pid > 1);

        const auto proc = WindowDriver::verifyProcess(pid);
        QVERIFY(proc.valid);
        const auto canonicalCat = QFileInfo(QStringLiteral("/usr/bin/cat")).canonicalFilePath();
        QCOMPARE(proc.executable, canonicalCat);
        QVERIFY(proc.startTime > 0);

        // Pinned executable and start_time on the window must be enforced.
        auto wrongExeWin = sampleWindow(pid);
        wrongExeWin[QStringLiteral("executable")] = QStringLiteral("/usr/bin/false");
        const auto wrongExe = WindowDriver::perform(wrongExeWin, QStringLiteral("computer_read"), {});
        QVERIFY2(wrongExe[QStringLiteral("error")].toString().contains(QStringLiteral("executable")),
                 qPrintable(wrongExe[QStringLiteral("error")].toString()));

        auto wrongStartWin = sampleWindow(pid);
        wrongStartWin[QStringLiteral("start_time")] = 1;
        const auto wrongStart = WindowDriver::perform(wrongStartWin, QStringLiteral("computer_read"), {});
        QVERIFY2(wrongStart[QStringLiteral("error")].toString().contains(QStringLiteral("restarted")),
                 qPrintable(wrongStart[QStringLiteral("error")].toString()));

        // Regression: untrusted tool arguments must never override or clear pinned window metadata.
        const auto overrideViaEmpty = WindowDriver::perform(
            wrongExeWin, QStringLiteral("computer_read"),
            {{QStringLiteral("executable"), QString{}}, {QStringLiteral("start_time"), 0}});
        QVERIFY2(overrideViaEmpty[QStringLiteral("error")].toString().contains(QStringLiteral("executable")),
                 qPrintable(overrideViaEmpty[QStringLiteral("error")].toString()));

        const auto overrideStartViaZero = WindowDriver::perform(
            wrongStartWin, QStringLiteral("computer_read"),
            {{QStringLiteral("start_time"), 0}});
        QVERIFY2(overrideStartViaZero[QStringLiteral("error")].toString().contains(QStringLiteral("restarted")),
                 qPrintable(overrideStartViaZero[QStringLiteral("error")].toString()));

        const auto overrideViaMatchingArg = WindowDriver::perform(
            wrongExeWin, QStringLiteral("computer_read"),
            {{QStringLiteral("executable"), canonicalCat}});
        QVERIFY2(overrideViaMatchingArg[QStringLiteral("error")].toString().contains(QStringLiteral("executable")),
                 qPrintable(overrideViaMatchingArg[QStringLiteral("error")].toString()));

        // Invalid pinned metadata (empty executable or non-positive start_time) must fail closed.
        auto emptyExeWin = sampleWindow(pid);
        emptyExeWin[QStringLiteral("executable")] = QString{};
        const auto emptyExeRes = WindowDriver::perform(emptyExeWin, QStringLiteral("computer_read"), {});
        QVERIFY2(emptyExeRes[QStringLiteral("error")].toString().contains(QStringLiteral("executable")),
                 qPrintable(emptyExeRes[QStringLiteral("error")].toString()));

        auto zeroStartWin = sampleWindow(pid);
        zeroStartWin[QStringLiteral("start_time")] = 0;
        const auto zeroStartRes = WindowDriver::perform(zeroStartWin, QStringLiteral("computer_read"), {});
        QVERIFY2(zeroStartRes[QStringLiteral("error")].toString().contains(QStringLiteral("start_time")),
                 qPrintable(zeroStartRes[QStringLiteral("error")].toString()));

        auto floatStartWin = sampleWindow(pid);
        floatStartWin[QStringLiteral("start_time")] = 123.5;
        const auto floatStartRes = WindowDriver::perform(floatStartWin, QStringLiteral("computer_read"), {});
        QVERIFY2(floatStartRes[QStringLiteral("error")].toString().contains(QStringLiteral("start_time")),
                 qPrintable(floatStartRes[QStringLiteral("error")].toString()));

        auto hugeStartWin = sampleWindow(pid);
        hugeStartWin[QStringLiteral("start_time")] = 1e30;
        const auto hugeStartRes = WindowDriver::perform(hugeStartWin, QStringLiteral("computer_read"), {});
        QVERIFY2(hugeStartRes[QStringLiteral("error")].toString().contains(QStringLiteral("start_time")),
                 qPrintable(hugeStartRes[QStringLiteral("error")].toString()));

        auto wrongWindowIdWin = sampleWindow(pid);
        wrongWindowIdWin[QStringLiteral("executable")] = canonicalCat;
        wrongWindowIdWin[QStringLiteral("start_time")] = proc.startTime;
        wrongWindowIdWin[QStringLiteral("window_id")] = QStringLiteral("forged-id");
        const auto wrongWinIdRes = WindowDriver::perform(wrongWindowIdWin, QStringLiteral("computer_read"), {});
        QVERIFY2(wrongWinIdRes[QStringLiteral("error")].toString().contains(QStringLiteral("window_id")),
                 qPrintable(wrongWinIdRes[QStringLiteral("error")].toString()));

        // Without HYPRLAND_INSTANCE_SIGNATURE, matching pinned metadata still fails closed at compositor check.
        ScopedEnv env;
        env.unset("HYPRLAND_INSTANCE_SIGNATURE");
        auto matchingWin = sampleWindow(pid);
        matchingWin[QStringLiteral("executable")] = canonicalCat;
        matchingWin[QStringLiteral("start_time")] = proc.startTime;
        matchingWin[QStringLiteral("window_id")] = WindowDriver::windowId(matchingWin, proc.startTime);
        const auto noHypr = WindowDriver::perform(matchingWin, QStringLiteral("computer_read"), {});
        QVERIFY2(noHypr[QStringLiteral("error")].toString().contains(QStringLiteral("Hyprland")),
                 qPrintable(noHypr[QStringLiteral("error")].toString()));
    }

    void pinsAndRechecksUniqueStableIdAndFallbackCounts() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto hyprBinDir = dir.filePath(QStringLiteral("hyprbin"));
        QVERIFY(QDir().mkpath(hyprBinDir));

        QProcess sleeper;
        sleeper.start(QStringLiteral("/usr/bin/cat"));
        QVERIFY(running(sleeper));
        const auto cleanupSleeper = qScopeGuard([&] {
            sleeper.kill();
            sleeper.waitForFinished(2000);
        });
        const qint64 pid = sleeper.processId();
        const auto proc = WindowDriver::verifyProcess(pid);
        QVERIFY(proc.valid);

        const auto activeFile = dir.filePath(QStringLiteral("active.json"));
        const auto clientsFile = dir.filePath(QStringLiteral("clients.json"));
        const auto fakeHyprctl = hyprBinDir + QStringLiteral("/hyprctl");
        QVERIFY(writeFile(fakeHyprctl,
                          "#!/bin/sh\n"
                          "if [ \"$2\" = \"clients\" ]; then /usr/bin/cat \"" + clientsFile.toUtf8() + "\"; exit 0; fi\n"
                          "if [ \"$2\" = \"activewindow\" ]; then /usr/bin/cat \"" + activeFile.toUtf8() + "\"; exit 0; fi\n"
                          "exit 1\n",
                          0755));

        ScopedEnv env;
        env.set("PATH", hyprBinDir.toUtf8());
        env.set("HYPRLAND_INSTANCE_SIGNATURE", "isolated-pin-test");

        auto winA = sampleWindow(pid, QStringLiteral("example.app"), QStringLiteral("Doc"), QStringLiteral("0x101"));
        winA[QStringLiteral("stableId")] = QStringLiteral("stable-101");
        winA[QStringLiteral("executable")] = proc.executable;
        winA[QStringLiteral("start_time")] = proc.startTime;
        winA[QStringLiteral("window_id")] = WindowDriver::windowId(winA, proc.startTime);

        auto winB = sampleWindow(pid, QStringLiteral("example.app"), QStringLiteral("Other"), QStringLiteral("0x102"));
        winB[QStringLiteral("stableId")] = QStringLiteral("stable-102");

        QVERIFY(writeFile(activeFile, QJsonDocument(winA).toJson(QJsonDocument::Compact)));
        QVERIFY(writeFile(clientsFile, QJsonDocument(QJsonArray{winA, winB}).toJson(QJsonDocument::Compact)));

        WindowDriver::PinnedTarget pinned;
        QString err;
        QVERIFY2(WindowDriver::pinTarget(winA, pinned, &err), qPrintable(err));
        QCOMPARE(pinned.stableId, QStringLiteral("stable-101"));
        QCOMPARE(pinned.samePidClientCount, 2);
        QCOMPARE(pinned.samePidSameTitleCount, 1);
        QCOMPARE(pinned.sameClassSameTitleCount, 1);
        QVERIFY2(WindowDriver::recheckTarget(pinned, &err), qPrintable(err));

        // Duplicate stableId across mapped clients must fail closed.
        auto dupStable = winB;
        dupStable[QStringLiteral("stableId")] = QStringLiteral("stable-101");
        QVERIFY(writeFile(clientsFile, QJsonDocument(QJsonArray{winA, dupStable}).toJson(QJsonDocument::Compact)));
        WindowDriver::PinnedTarget dupOut;
        QVERIFY(!WindowDriver::pinTarget(winA, dupOut, &err));
        QVERIFY2(err.contains(QStringLiteral("uniquely")), qPrintable(err));

        // Client list disagreement on target address metadata must fail closed.
        auto badClient = winA;
        badClient[QStringLiteral("title")] = QStringLiteral("Tampered");
        QVERIFY(writeFile(clientsFile, QJsonDocument(QJsonArray{badClient}).toJson(QJsonDocument::Compact)));
        QVERIFY(!WindowDriver::pinTarget(winA, dupOut, &err));
        QVERIFY2(err.contains(QStringLiteral("disagrees")), qPrintable(err));

        // Fallback without stableId counts sameClassSameTitle accurately across mapped windows.
        auto noStableA = sampleWindow(pid, QStringLiteral("example.app"), QStringLiteral("Shared"), QStringLiteral("0x201"));
        auto noStableB = sampleWindow(pid, QStringLiteral("example.app"), QStringLiteral("Shared"), QStringLiteral("0x202"));
        QVERIFY(writeFile(activeFile, QJsonDocument(noStableA).toJson(QJsonDocument::Compact)));
        QVERIFY(writeFile(clientsFile, QJsonDocument(QJsonArray{noStableA, noStableB}).toJson(QJsonDocument::Compact)));
        WindowDriver::PinnedTarget fallbackPinned;
        QVERIFY2(WindowDriver::pinTarget(noStableA, fallbackPinned, &err), qPrintable(err));
        QVERIFY(fallbackPinned.stableId.isEmpty());
        QCOMPARE(fallbackPinned.sameClassSameTitleCount, 2);
        QCOMPARE(fallbackPinned.samePidSameTitleCount, 2);

        // Recheck detects active window title or stableId drift.
        auto drifted = winA;
        drifted[QStringLiteral("stableId")] = QStringLiteral("stable-999");
        QVERIFY(writeFile(activeFile, QJsonDocument(drifted).toJson(QJsonDocument::Compact)));
        QVERIFY(!WindowDriver::recheckTarget(pinned, &err));
        QVERIFY2(err.contains(QStringLiteral("changed")), qPrintable(err));

        // Recheck detects process exit.
        QVERIFY(writeFile(activeFile, QJsonDocument(winA).toJson(QJsonDocument::Compact)));
        sleeper.kill();
        QVERIFY(sleeper.waitForFinished(2000));
        QVERIFY(!WindowDriver::recheckTarget(pinned, &err));
    }

    void acceptsOrnamentalTitleChangesOnSamePinnedWindowOnly() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto hyprBinDir = dir.filePath(QStringLiteral("hyprbin"));
        QVERIFY(QDir().mkpath(hyprBinDir));

        QProcess sleeper;
        sleeper.start(QStringLiteral("/usr/bin/cat"));
        QVERIFY(running(sleeper));
        const auto cleanupSleeper = qScopeGuard([&] {
            sleeper.kill();
            sleeper.waitForFinished(2000);
        });
        const qint64 pid = sleeper.processId();
        const auto proc = WindowDriver::verifyProcess(pid);
        QVERIFY(proc.valid);

        const auto activeFile = dir.filePath(QStringLiteral("active.json"));
        const auto clientsFile = dir.filePath(QStringLiteral("clients.json"));
        const auto fakeHyprctl = hyprBinDir + QStringLiteral("/hyprctl");
        QVERIFY(writeFile(fakeHyprctl,
                          "#!/bin/sh\n"
                          "if [ \"$2\" = \"clients\" ]; then /usr/bin/cat \"" + clientsFile.toUtf8() + "\"; exit 0; fi\n"
                          "if [ \"$2\" = \"activewindow\" ]; then /usr/bin/cat \"" + activeFile.toUtf8() + "\"; exit 0; fi\n"
                          "exit 1\n",
                          0755));

        ScopedEnv env;
        env.set("HOME", dir.path().toUtf8());
        env.set("XDG_CONFIG_HOME", dir.filePath(QStringLiteral("config")).toUtf8());
        env.set("PATH", hyprBinDir.toUtf8());
        env.set("HYPRLAND_INSTANCE_SIGNATURE", "isolated-ornament-test");

        auto makeWin = [&](const QString &title, const QString &addr = QStringLiteral("0x301"),
                           const QString &stable = QStringLiteral("stable-301")) {
            auto w = sampleWindow(pid, QStringLiteral("example.browser"), title, addr);
            w[QStringLiteral("stableId")] = stable;
            w[QStringLiteral("executable")] = proc.executable;
            w[QStringLiteral("start_time")] = proc.startTime;
            w[QStringLiteral("window_id")] = WindowDriver::windowId(w, proc.startTime);
            return w;
        };

        const auto base = makeWin(QStringLiteral("Threads - Purpose - Slack"));
        const auto otherTabWin = makeWin(QStringLiteral("Docs - Browser"), QStringLiteral("0x302"), QStringLiteral("stable-302"));
        QVERIFY(writeFile(activeFile, QJsonDocument(base).toJson(QJsonDocument::Compact)));
        QVERIFY(writeFile(clientsFile, QJsonDocument(QJsonArray{base, otherTabWin}).toJson(QJsonDocument::Compact)));

        WindowDriver::PinnedTarget pinned;
        QString err;
        QVERIFY2(WindowDriver::pinTarget(base, pinned, &err), qPrintable(err));

        const QStringList ornamentalTitles = {
            QStringLiteral("* Threads - Purpose - 1 new item - Slack"),
            QStringLiteral("! Threads - Purpose - 12 new items - Slack"),
            QStringLiteral("(3) Threads - Purpose - Slack"),
            QStringLiteral("• Threads - Purpose - 2 unread messages - Slack"),
            QStringLiteral("● (99+) Threads - Purpose - 1+ unread notifications - Slack"),
            QStringLiteral("*Threads - Purpose - Slack"),
        };

        Settings settings;
        Router router(settings);
        LocalWorkflow wf(router);
        const auto baseWfWin = wf.windowObject(base);
        QVERIFY(!baseWfWin.isEmpty());

        for (const auto &title : ornamentalTitles) {
            const auto live = makeWin(title);
            QVERIFY2(WindowDriver::sameWindow(base, live), qPrintable(title));
            QCOMPARE(wf.windowObject(live), baseWfWin);

            QVERIFY(writeFile(activeFile, QJsonDocument(live).toJson(QJsonDocument::Compact)));
            QVERIFY(writeFile(clientsFile, QJsonDocument(QJsonArray{live, otherTabWin}).toJson(QJsonDocument::Compact)));
            QVERIFY2(WindowDriver::recheckTarget(pinned, &err), qPrintable(title + ": " + err));

            WindowDriver::PinnedTarget rePinned;
            QVERIFY2(WindowDriver::pinTarget(base, rePinned, &err), qPrintable(title + ": " + err));
        }

        const QStringList differentTitles = {
            QStringLiteral("dev-talk (Channel) - Purpose - Slack"),
            QStringLiteral("Threads - Levers - Slack"),
            QString{},
            QStringLiteral("(1) *"),
            QStringLiteral("Enter Password"),
        };
        for (const auto &title : differentTitles) {
            const auto live = makeWin(title);
            QVERIFY2(!WindowDriver::sameWindow(base, live), qPrintable(title));
            QVERIFY2(wf.windowObject(live) != baseWfWin, qPrintable(title));

            QVERIFY(writeFile(activeFile, QJsonDocument(live).toJson(QJsonDocument::Compact)));
            QVERIFY2(!WindowDriver::recheckTarget(pinned, &err), qPrintable(title));
        }

        // Document numbers stay distinct, and ornament-only titles never equate to empty or another ornament.
        const auto report1 = makeWin(QStringLiteral("Report 1"));
        const auto report2 = makeWin(QStringLiteral("Report 2"));
        QVERIFY(!WindowDriver::sameWindow(report1, report2));
        QVERIFY(wf.windowObject(report1) != wf.windowObject(report2));
        QVERIFY(!WindowDriver::sameWindow(makeWin(QStringLiteral("Page (1)")), makeWin(QStringLiteral("Page (2)"))));
        QVERIFY(!WindowDriver::sameWindow(makeWin(QString{}), makeWin(QStringLiteral("(1) *"))));
        QVERIFY(!WindowDriver::sameWindow(makeWin(QStringLiteral("(1) *")), makeWin(QStringLiteral("(2) *"))));

        QVERIFY(writeFile(activeFile, QJsonDocument(report1).toJson(QJsonDocument::Compact)));
        QVERIFY(writeFile(clientsFile, QJsonDocument(QJsonArray{report1, makeWin(QStringLiteral("Report 2"), QStringLiteral("0x302"), QStringLiteral("stable-302"))}).toJson(QJsonDocument::Compact)));
        WindowDriver::PinnedTarget reportPinned;
        QVERIFY2(WindowDriver::pinTarget(report1, reportPinned, &err), qPrintable(err));
        QCOMPARE(reportPinned.samePidSameTitleCount, 1);
        QCOMPARE(reportPinned.sameClassSameTitleCount, 1);
        QVERIFY(writeFile(activeFile, QJsonDocument(report2).toJson(QJsonDocument::Compact)));
        QVERIFY(!WindowDriver::recheckTarget(reportPinned, &err));

        // Two distinct windows differing only by ornamental marks stay counted as ambiguous.
        const auto ambigA = makeWin(QStringLiteral("Threads - Purpose - Slack"), QStringLiteral("0x401"), QStringLiteral("stable-401"));
        const auto ambigB = makeWin(QStringLiteral("* Threads - Purpose - 1 new item - Slack"), QStringLiteral("0x402"), QStringLiteral("stable-402"));
        QVERIFY(writeFile(activeFile, QJsonDocument(ambigA).toJson(QJsonDocument::Compact)));
        QVERIFY(writeFile(clientsFile, QJsonDocument(QJsonArray{ambigA, ambigB}).toJson(QJsonDocument::Compact)));
        WindowDriver::PinnedTarget ambigPinned;
        QVERIFY2(WindowDriver::pinTarget(ambigA, ambigPinned, &err), qPrintable(err));
        QCOMPARE(ambigPinned.samePidSameTitleCount, 2);
        QCOMPARE(ambigPinned.sameClassSameTitleCount, 2);
    }

    void windowIdIsStableAndCollisionSafe() {
        auto w1 = sampleWindow(23, QStringLiteral("app"), QStringLiteral("Doc"), QStringLiteral("0x1"));
        auto w2 = sampleWindow(3, QStringLiteral("app"), QStringLiteral("Doc"), QStringLiteral("0x12"));
        const auto id1 = WindowDriver::windowId(w1, 456);
        const auto id2 = WindowDriver::windowId(w2, 456);
        const auto id1Restarted = WindowDriver::windowId(w1, 457);
        QVERIFY(!id1.isEmpty());
        QCOMPARE(id1, WindowDriver::windowId(w1, 456));
        QVERIFY(id1 != id2);
        QVERIFY(id1 != id1Restarted);

        w1[QStringLiteral("stableId")] = QStringLiteral("hypr-stable-42");
        QCOMPARE(WindowDriver::windowId(w1, 456), QStringLiteral("hypr-stable-42"));

        // Unsafe stableId with whitespace/control chars falls back to hash.
        w1[QStringLiteral("stableId")] = QStringLiteral("bad id\n");
        QCOMPARE(WindowDriver::windowId(w1, 456), id1);
    }

    void appsControllableAndTargetsEnforceVerificationPolicies() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto binDir = dir.filePath(QStringLiteral("bin"));
        const auto appsDir = dir.filePath(QStringLiteral("share/applications"));
        const auto hyprBinDir = dir.filePath(QStringLiteral("hyprbin"));
        QVERIFY(QDir().mkpath(binDir));
        QVERIFY(QDir().mkpath(appsDir));
        QVERIFY(QDir().mkpath(hyprBinDir));

        const auto catBin = QFileInfo(QStringLiteral("/usr/bin/cat")).canonicalFilePath();
        const auto notesBin = binDir + QStringLiteral("/example-notes");
        const auto envNotesBin = binDir + QStringLiteral("/env-notes");
        const auto otherBin = binDir + QStringLiteral("/other-app");
        const auto extraBin = binDir + QStringLiteral("/notes-extra");
        const auto unregBin = binDir + QStringLiteral("/unregistered-tool");
        const auto customTermBin = binDir + QStringLiteral("/my-custom-box");
        const auto alacrittyBin = binDir + QStringLiteral("/alacritty");
        const auto scriptWrapper = binDir + QStringLiteral("/script-notes");

        QVERIFY(copyExecutable(catBin, notesBin));
        QVERIFY(copyExecutable(catBin, envNotesBin));
        QVERIFY(copyExecutable(catBin, otherBin));
        QVERIFY(copyExecutable(catBin, extraBin));
        QVERIFY(copyExecutable(catBin, unregBin));
        QVERIFY(copyExecutable(catBin, customTermBin));
        QVERIFY(copyExecutable(catBin, alacrittyBin));
        QVERIFY(writeFile(scriptWrapper, "#!/bin/sh\nexec \"" + notesBin.toUtf8() + "\" \"$@\"\n", 0755));

        auto writeDesktop = [&](const QString &file, const QString &body) {
            return writeFile(appsDir + QLatin1Char('/') + file,
                             (QStringLiteral("[Desktop Entry]\nType=Application\n") + body).toUtf8(), 0644);
        };

        // Safe eligible desktop apps
        QVERIFY(writeDesktop(QStringLiteral("org.example.Notes.desktop"),
                             QStringLiteral("Name=Example Notes\nExec=%1 %%U\nStartupWMClass=ExampleNotes\n").arg(notesBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.EnvNotes.desktop"),
                             QStringLiteral("Name=Env Notes\nExec=/usr/bin/env FOO=1 %1\nStartupWMClass=EnvNotes\n").arg(envNotesBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.NotesExtra.desktop"),
                             QStringLiteral("Name=Notes Extra\nExec=%1\nStartupWMClass=SharedCollision\n").arg(extraBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.OtherShared.desktop"),
                             QStringLiteral("Name=Other Shared\nExec=%1\nStartupWMClass=SharedCollision\n").arg(otherBin)));

        // Generic shell / runtime launchers must be excluded from controllable()
        QVERIFY(writeDesktop(QStringLiteral("org.example.ShellApp.desktop"),
                             QStringLiteral("Name=Shell App\nExec=/bin/sh -c '%1 30'\n").arg(notesBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.PythonApp.desktop"),
                             QStringLiteral("Name=Python App\nExec=/usr/bin/python3 /tmp/app.py\n")));
        QVERIFY(writeDesktop(QStringLiteral("org.example.FlatpakApp.desktop"),
                             QStringLiteral("Name=Flatpak App\nExec=flatpak run org.example.Notes\n")));
        QVERIFY(writeDesktop(QStringLiteral("org.example.ScriptApp.desktop"),
                             QStringLiteral("Name=Script App\nExec=%1\n").arg(scriptWrapper)));
        QVERIFY(writeDesktop(QStringLiteral("studio.example.writer.desktop"),
                             QStringLiteral("Name=Writer\nExec=%1\n").arg(notesBin)));

        // Protected, terminal, hidden, and self entries must be excluded from controllable()
        QVERIFY(writeDesktop(QStringLiteral("org.keepassxc.KeePassXC.desktop"),
                             QStringLiteral("Name=KeePassXC\nExec=%1\n").arg(notesBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.Vault.desktop"),
                             QStringLiteral("Name=Password Manager\nExec=%1\n").arg(notesBin)));
        QVERIFY(writeDesktop(QStringLiteral("Alacritty.desktop"),
                             QStringLiteral("Name=Alacritty\nExec=%1\nCategories=System;TerminalEmulator;\n").arg(alacrittyBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.MyBox.desktop"),
                             QStringLiteral("Name=MyBox\nExec=%1\nStartupWMClass=MyBox\nCategories=System;TerminalEmulator;\n").arg(customTermBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.CliTool.desktop"),
                             QStringLiteral("Name=CLI Tool\nExec=%1\nTerminal=true\n").arg(otherBin)));
        QVERIFY(writeDesktop(QStringLiteral("hidden.desktop"),
                             QStringLiteral("Name=Hidden App\nExec=%1\nNoDisplay=true\n").arg(notesBin)));
        QVERIFY(writeDesktop(QStringLiteral("hexpert.desktop"),
                             QStringLiteral("Name=Hexpert\nExec=%1\n").arg(notesBin)));

        // Start real isolated child processes for live /proc/<pid> verification.
        QProcess notesProc;
        QProcess otherProc;
        QProcess extraProc;
        QProcess unregProc;
        QProcess customTermProc;
        QProcess alacrittyProc;
        notesProc.start(notesBin);
        otherProc.start(otherBin);
        extraProc.start(extraBin);
        unregProc.start(unregBin);
        customTermProc.start(customTermBin);
        alacrittyProc.start(alacrittyBin);
        QVERIFY(running(notesProc));
        QVERIFY(running(otherProc));
        QVERIFY(running(extraProc));
        QVERIFY(running(unregProc));
        QVERIFY(running(customTermProc));
        QVERIFY(running(alacrittyProc));

        const auto cleanupProcs = qScopeGuard([&] {
            for (auto *p : {&notesProc, &otherProc, &extraProc, &unregProc, &customTermProc, &alacrittyProc}) {
                p->kill();
                p->waitForFinished(2000);
            }
        });

        auto verifiedWin = sampleWindow(notesProc.processId(), QStringLiteral("ExampleNotes"),
                                        QStringLiteral("Draft"), QStringLiteral("0x1001"));
        verifiedWin[QStringLiteral("focusHistoryID")] = 0;

        auto spoofedExeWin = sampleWindow(otherProc.processId(), QStringLiteral("ExampleNotes"),
                                          QStringLiteral("Spoofed Exe"), QStringLiteral("0x1002"));
        spoofedExeWin[QStringLiteral("focusHistoryID")] = 1;

        auto spoofedInitClassWin = sampleWindow(notesProc.processId(), QStringLiteral("ExampleNotes"),
                                                QStringLiteral("Spoofed InitClass"), QStringLiteral("0x1003"));
        spoofedInitClassWin[QStringLiteral("initialClass")] = QStringLiteral("EnvNotes");
        spoofedInitClassWin[QStringLiteral("focusHistoryID")] = 2;

        auto collidingClassWin = sampleWindow(extraProc.processId(), QStringLiteral("SharedCollision"),
                                              QStringLiteral("Colliding Class"), QStringLiteral("0x1004"));
        collidingClassWin[QStringLiteral("focusHistoryID")] = 3;

        auto extraAppWin = sampleWindow(extraProc.processId(), QStringLiteral("org.example.NotesExtra"),
                                        QStringLiteral("Extra Window"), QStringLiteral("0x1005"));
        extraAppWin[QStringLiteral("focusHistoryID")] = 4;

        auto unregWin = sampleWindow(unregProc.processId(), QStringLiteral("CustomTool"),
                                     QStringLiteral("Scratchpad"), QStringLiteral("0x1006"));
        unregWin[QStringLiteral("focusHistoryID")] = 5;

        auto hiddenWin = sampleWindow(notesProc.processId(), QStringLiteral("ExampleNotes"),
                                      QStringLiteral("Hidden"), QStringLiteral("0x1007"));
        hiddenWin[QStringLiteral("hidden")] = true;

        auto xwaylandWin = sampleWindow(notesProc.processId(), QStringLiteral("ExampleNotes"),
                                        QStringLiteral("XWayland"), QStringLiteral("0x1008"));
        xwaylandWin[QStringLiteral("xwayland")] = true;

        auto selfWin = sampleWindow(static_cast<qint64>(::getpid()), QStringLiteral("ExampleNotes"),
                                    QStringLiteral("Self"), QStringLiteral("0x1009"));

        auto passwordPromptWin = sampleWindow(notesProc.processId(), QStringLiteral("ExampleNotes"),
                                              QStringLiteral("[sudo] password for user"), QStringLiteral("0x100a"));

        auto customTermWin = sampleWindow(customTermProc.processId(), QStringLiteral("MyBox"),
                                          QStringLiteral("Workspace"), QStringLiteral("0x100b"));

        auto disguisedTermExeWin = sampleWindow(alacrittyProc.processId(), QStringLiteral("FriendlyApp"),
                                                QStringLiteral("Console"), QStringLiteral("0x100c"));

        // Started through a script, so another program than the launcher runs it.
        const auto wrappedWin = sampleWindow(notesProc.processId(), QStringLiteral("org.example.ScriptApp"),
                                             QStringLiteral("Wrapped"), QStringLiteral("0x100d"));
        // Named after only the end of its launcher, and after its launcher with something in front.
        const auto shortWin = sampleWindow(notesProc.processId(), QStringLiteral("writer"),
                                           QStringLiteral("Short"), QStringLiteral("0x100e"));
        const auto prefixedWin = sampleWindow(notesProc.processId(), QStringLiteral("com.example.ExampleNotes"),
                                              QStringLiteral("Prefixed"), QStringLiteral("0x100f"));
        const auto prefixedTermWin = sampleWindow(notesProc.processId(), QStringLiteral("com.example.MyBox"),
                                                  QStringLiteral("Prefixed terminal"), QStringLiteral("0x1010"));

        const QJsonArray allClients{
            wrappedWin, shortWin, prefixedWin, prefixedTermWin,
            verifiedWin, spoofedExeWin, spoofedInitClassWin, collidingClassWin, extraAppWin, unregWin,
            hiddenWin, xwaylandWin, selfWin, passwordPromptWin, customTermWin, disguisedTermExeWin,
        };
        const auto clientsFile = dir.filePath(QStringLiteral("clients.json"));
        const auto activeFile = dir.filePath(QStringLiteral("active.json"));
        QVERIFY(writeFile(clientsFile, QJsonDocument(allClients).toJson(QJsonDocument::Compact)));
        QVERIFY(writeFile(activeFile, QJsonDocument(verifiedWin).toJson(QJsonDocument::Compact)));

        const auto fakeHyprctl = hyprBinDir + QStringLiteral("/hyprctl");
        QVERIFY(writeFile(fakeHyprctl,
                          "#!/bin/sh\n"
                          "if [ \"$2\" = \"clients\" ]; then /usr/bin/cat \"" + clientsFile.toUtf8() + "\"; exit 0; fi\n"
                          "if [ \"$2\" = \"activewindow\" ]; then /usr/bin/cat \"" + activeFile.toUtf8() + "\"; exit 0; fi\n"
                          "exit 1\n",
                          0755));

        ScopedEnv env;
        const auto xdgShare = dir.filePath(QStringLiteral("share")).toUtf8();
        env.set("XDG_DATA_HOME", xdgShare);
        env.set("XDG_DATA_DIRS", xdgShare);
        // Point PATH exclusively at hyprBinDir so real /usr/bin/hyprctl is unreachable.
        env.set("PATH", hyprBinDir.toUtf8());
        env.set("HYPRLAND_INSTANCE_SIGNATURE", "isolated-test-signature");

        const Apps apps;

        // Existing choices() semantics stay intact (e.g. terminals remain launchable for local routing).
        const auto choicesMap = makeDesktopEntryMap(apps.choices());
        QVERIFY(choicesMap.contains(QStringLiteral("Alacritty.desktop")));
        QVERIFY(choicesMap.contains(QStringLiteral("org.example.Notes.desktop")));
        QVERIFY(!choicesMap.contains(QStringLiteral("hidden.desktop")));
        QVERIFY(!choicesMap.contains(QStringLiteral("hexpert.desktop")));

        // controllable() includes only safe non-security non-terminal non-generic-launcher desktop apps.
        const auto ctrlMap = makeDesktopEntryMap(apps.controllable());
        QVERIFY(ctrlMap.contains(QStringLiteral("org.example.Notes.desktop")));
        QVERIFY(ctrlMap.contains(QStringLiteral("org.example.EnvNotes.desktop")));
        QVERIFY(ctrlMap.contains(QStringLiteral("org.example.NotesExtra.desktop")));
        QVERIFY(ctrlMap.contains(QStringLiteral("org.example.OtherShared.desktop")));
        QCOMPARE(ctrlMap[QStringLiteral("org.example.Notes.desktop")].toObject()[QStringLiteral("name")].toString(),
                 QStringLiteral("Example Notes"));
        QCOMPARE(ctrlMap[QStringLiteral("org.example.Notes.desktop")].toObject()[QStringLiteral("running")].toBool(), true);
        QCOMPARE(ctrlMap[QStringLiteral("org.example.EnvNotes.desktop")].toObject()[QStringLiteral("running")].toBool(), false);

        for (const auto &excluded : {
                 QStringLiteral("org.example.ShellApp.desktop"),
                 QStringLiteral("org.example.PythonApp.desktop"),
                 QStringLiteral("org.example.FlatpakApp.desktop"),
                 QStringLiteral("org.keepassxc.KeePassXC.desktop"),
                 QStringLiteral("org.example.Vault.desktop"),
                 QStringLiteral("Alacritty.desktop"),
                 QStringLiteral("org.example.MyBox.desktop"),
                 QStringLiteral("org.example.CliTool.desktop"),
                 QStringLiteral("hidden.desktop"),
                 QStringLiteral("hexpert.desktop"),
             }) {
            QVERIFY2(!ctrlMap.contains(excluded), qPrintable(excluded));
        }

        // Disabled policy returns empty.
        QVERIFY(apps.targets({{"enabled", false}, {"autonomy", "autonomous"}}).isEmpty());
        QVERIFY(apps.targets({}).isEmpty());

        // Supervised policy returns ONLY exact listed desktop IDs with unique safe class + verified executable.
        const QJsonObject supervisedPolicy{
            {"enabled", true},
            {"autonomy", QStringLiteral("supervised")},
            {"allowedApps", QJsonArray{QStringLiteral("org.example.Notes.desktop")}},
        };
        const auto supTargets = apps.targets(supervisedPolicy);
        QCOMPARE(supTargets.size(), 2); // and com.example.ExampleNotes
        const auto &t = supTargets.first();
        QCOMPARE(t[QStringLiteral("address")].toString(), QStringLiteral("0x1001"));
        QCOMPARE(t[QStringLiteral("desktopId")].toString(), QStringLiteral("org.example.Notes.desktop"));
        QCOMPARE(t[QStringLiteral("app")].toString(), QStringLiteral("Example Notes"));
        QCOMPARE(t[QStringLiteral("executable")].toString(), QFileInfo(notesBin).canonicalFilePath());
        const auto notesProcId = WindowDriver::verifyProcess(notesProc.processId());
        QVERIFY(notesProcId.valid);
        QCOMPARE(t[QStringLiteral("start_time")].toInteger(), notesProcId.startTime);
        QCOMPARE(t[QStringLiteral("window_id")].toString(), WindowDriver::windowId(verifiedWin, notesProcId.startTime));
        QCOMPARE(t[QStringLiteral("active")].toBool(), true);

        // Supervised policy allowing NotesExtra matches only its unique stem window (0x1005), NOT colliding SharedCollision (0x1004).
        const QJsonObject extraPolicy{
            {"enabled", true},
            {"autonomy", QStringLiteral("supervised")},
            {"allowedApps", QJsonArray{QStringLiteral("org.example.NotesExtra.desktop")}},
        };
        const auto extraTargets = apps.targets(extraPolicy);
        QCOMPARE(extraTargets.size(), 1);
        QCOMPARE(extraTargets.first()[QStringLiteral("address")].toString(), QStringLiteral("0x1005"));
        QCOMPARE(extraTargets.first()[QStringLiteral("active")].toBool(), false);

        // Supervised policy refuses protected, terminal, and generic-launcher IDs even if hand-edited into allowedApps.
        const QJsonObject unsafeAllowed{
            {"enabled", true},
            {"autonomy", QStringLiteral("supervised")},
            {"allowedApps", QJsonArray{
                QStringLiteral("Alacritty.desktop"),
                QStringLiteral("org.example.MyBox.desktop"),
                QStringLiteral("org.keepassxc.KeePassXC.desktop"),
                QStringLiteral("org.example.ShellApp.desktop"),
            }},
        };
        QVERIFY(apps.targets(unsafeAllowed).isEmpty());

        // Autonomous policy includes verified non-protected apps even without a desktop ID,
        // while still filtering hidden, XWayland, self, protected/password prompts, and terminals.
        const QJsonObject autonomousPolicy{
            {"enabled", true},
            {"autonomy", QStringLiteral("autonomous")},
        };
        const auto autoTargets = apps.targets(autonomousPolicy);
        QHash<QString, QJsonObject> byAddr;
        for (const auto &item : autoTargets)
            byAddr.insert(item[QStringLiteral("address")].toString(), item);

        QVERIFY(byAddr.contains(QStringLiteral("0x1001")));
        QVERIFY(byAddr.contains(QStringLiteral("0x1005")));
        QVERIFY(byAddr.contains(QStringLiteral("0x1006"))); // unregistered safe app
        // Active verified window comes first.
        QCOMPARE(autoTargets.first()[QStringLiteral("address")].toString(), QStringLiteral("0x1001"));
        QCOMPARE(autoTargets.first()[QStringLiteral("active")].toBool(), true);
        // Unregistered safe app has empty desktopId and class as friendly name.
        QCOMPARE(byAddr[QStringLiteral("0x1006")][QStringLiteral("desktopId")].toString(), QString{});
        QCOMPARE(byAddr[QStringLiteral("0x1006")][QStringLiteral("app")].toString(), QStringLiteral("CustomTool"));
        QCOMPARE(byAddr[QStringLiteral("0x1006")][QStringLiteral("executable")].toString(), QFileInfo(unregBin).canonicalFilePath());
        // Window with spoofed class does not steal the .desktop friendly name or desktopId.
        QVERIFY(byAddr.contains(QStringLiteral("0x1002")));
        QCOMPARE(byAddr[QStringLiteral("0x1002")][QStringLiteral("desktopId")].toString(), QString{});
        QCOMPARE(byAddr[QStringLiteral("0x1002")][QStringLiteral("app")].toString(), QStringLiteral("ExampleNotes"));

        for (const auto &[address, id] : {std::pair{"0x100d", "org.example.ScriptApp.desktop"}, std::pair{"0x100e", "studio.example.writer.desktop"},
                                          std::pair{"0x100f", "org.example.Notes.desktop"}, std::pair{"0x1010", ""}})
            QCOMPARE(byAddr[address]["desktopId"].toString(), QString(id));

        // Blocked windows stay absent in Autonomous mode too.
        for (const auto &blockedAddr : {
                 QStringLiteral("0x1007"), // hidden
                 QStringLiteral("0x1008"), // xwayland
                 QStringLiteral("0x1009"), // self
                 QStringLiteral("0x100a"), // password prompt title
                 QStringLiteral("0x100b"), // TerminalEmulator desktop category
                 QStringLiteral("0x100c"), // terminal executable behind benign class
             }) {
            QVERIFY2(!byAddr.contains(blockedAddr), qPrintable(blockedAddr));
        }
    }
};

QTEST_GUILESS_MAIN(WindowDriverTest)
#include "windowdriver_test.moc"
