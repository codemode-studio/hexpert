#include "helperprocess.h"
#include "windowcapture.h"
#include "windowdriver.h"

#include <QFileInfo>
#include <QJsonObject>
#include <QProcess>
#include <QScopeGuard>
#include <QTest>
#include <unistd.h>

namespace {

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

} // namespace

class WindowCaptureTest : public QObject {
    Q_OBJECT

    ScopedEnv m_baseEnv;

private:
    static QJsonObject sampleWindow(
        qint64 pid,
        const QString &cls = QStringLiteral("example.app"),
        const QString &title = QStringLiteral("Example Document"),
        const QString &exe = QStringLiteral("/usr/bin/true"),
        qint64 startTime = 123456) {
        return {
            {"address", QStringLiteral("0x55a605f68c30")},
            {"pid", pid},
            {"class", cls},
            {"initialClass", cls},
            {"title", title},
            {"initialTitle", title},
            {"mapped", true},
            {"hidden", false},
            {"visible", true},
            {"xwayland", false},
            {"acceptsInput", true},
            {"stableId", QStringLiteral("18000001")},
            {"executable", exe},
            {"start_time", startTime},
        };
    }

private slots:
    void initTestCase() {
        m_baseEnv.unset("HYPRLAND_INSTANCE_SIGNATURE");
        m_baseEnv.unset("WAYLAND_DISPLAY");
    }

    void rejectsUnsupportedTools() {
        for (const auto &tool : {QStringLiteral("computer_click"), QStringLiteral("computer_read"),
                                 QStringLiteral("computer_exec"), QString{}}) {
            const auto res = WindowCapture::perform(sampleWindow(12345), tool, {});
            QVERIFY2(res.contains(QStringLiteral("error")), qPrintable(tool));
            QVERIFY(!res.contains(QStringLiteral("image")));
            QVERIFY(!res.contains(QStringLiteral("text")));
        }
    }

    void rejectsInvalidZoomAndOcrArguments() {
        const auto win = sampleWindow(12345);
        const QList<QJsonObject> badZoomArgs = {
            {},
            {{"x", 0}, {"y", 0}, {"width", 100}},
            {{"x", -1}, {"y", 0}, {"width", 100}, {"height", 100}},
            {{"x", 0}, {"y", -5}, {"width", 100}, {"height", 100}},
            {{"x", 0}, {"y", 0}, {"width", 0}, {"height", 100}},
            {{"x", 0}, {"y", 0}, {"width", 100}, {"height", -10}},
            {{"x", 0}, {"y", 0}, {"width", 1e30}, {"height", 100}},
            {{"x", QStringLiteral("0")}, {"y", 0}, {"width", 100}, {"height", 100}},
        };
        for (const auto &args : badZoomArgs) {
            const auto res = WindowCapture::perform(win, QStringLiteral("computer_zoom"), args);
            QVERIFY(res.contains(QStringLiteral("error")));
            QVERIFY2(res[QStringLiteral("error")].toString().contains(QStringLiteral("computer_zoom")),
                     qPrintable(res[QStringLiteral("error")].toString()));
        }

        const QList<QJsonObject> badOcrArgs = {
            {{"max_chars", 0}},
            {{"max_chars", -20}},
            {{"max_chars", 100.5}},
            {{"max_chars", 1e30}},
            {{"max_chars", 9223372036854775808.0}},
            {{"max_chars", QStringLiteral("600")}},
            {{"max_chars", true}},
            {{"max_chars", QJsonValue::Null}},
        };
        for (const auto &args : badOcrArgs) {
            const auto res = WindowCapture::perform(win, QStringLiteral("computer_ocr"), args);
            QVERIFY(res.contains(QStringLiteral("error")));
            QVERIFY2(res[QStringLiteral("error")].toString().contains(QStringLiteral("computer_ocr")),
                     qPrintable(res[QStringLiteral("error")].toString()));
        }
    }

    void rejectsMalformedUnpinnedAndSelfWindows() {
        auto badAddr = sampleWindow(12345);
        badAddr[QStringLiteral("address")] = QStringLiteral("not-an-address");
        QVERIFY(WindowCapture::perform(badAddr, QStringLiteral("computer_screenshot"), {})
                    .contains(QStringLiteral("error")));

        auto badPid = sampleWindow(1);
        QVERIFY(WindowCapture::perform(badPid, QStringLiteral("computer_screenshot"), {})
                    .contains(QStringLiteral("error")));

        auto emptyClass = sampleWindow(12345, QString{});
        QVERIFY(WindowCapture::perform(emptyClass, QStringLiteral("computer_screenshot"), {})
                    .contains(QStringLiteral("error")));

        auto noTitle = sampleWindow(12345);
        noTitle.remove(QStringLiteral("title"));
        QVERIFY(WindowCapture::perform(noTitle, QStringLiteral("computer_screenshot"), {})
                    .contains(QStringLiteral("error")));

        auto nonStringTitle = sampleWindow(12345);
        nonStringTitle[QStringLiteral("title")] = 123;
        QVERIFY(WindowCapture::perform(nonStringTitle, QStringLiteral("computer_screenshot"), {})
                    .contains(QStringLiteral("error")));

        auto noExe = sampleWindow(12345);
        noExe.remove(QStringLiteral("executable"));
        const auto noExeRes = WindowCapture::perform(noExe, QStringLiteral("computer_screenshot"), {});
        QVERIFY2(noExeRes[QStringLiteral("error")].toString().contains(QStringLiteral("executable")),
                 qPrintable(noExeRes[QStringLiteral("error")].toString()));

        auto noStart = sampleWindow(12345);
        noStart.remove(QStringLiteral("start_time"));
        const auto noStartRes = WindowCapture::perform(noStart, QStringLiteral("computer_screenshot"), {});
        QVERIFY2(noStartRes[QStringLiteral("error")].toString().contains(QStringLiteral("start_time")),
                 qPrintable(noStartRes[QStringLiteral("error")].toString()));

        auto floatStart = sampleWindow(12345);
        floatStart[QStringLiteral("start_time")] = 1234.5;
        const auto floatStartRes = WindowCapture::perform(floatStart, QStringLiteral("computer_screenshot"), {});
        QVERIFY2(floatStartRes[QStringLiteral("error")].toString().contains(QStringLiteral("start_time")),
                 qPrintable(floatStartRes[QStringLiteral("error")].toString()));

        auto hugeStart = sampleWindow(12345);
        hugeStart[QStringLiteral("start_time")] = 1e30;
        const auto hugeStartRes = WindowCapture::perform(hugeStart, QStringLiteral("computer_screenshot"), {});
        QVERIFY2(hugeStartRes[QStringLiteral("error")].toString().contains(QStringLiteral("start_time")),
                 qPrintable(hugeStartRes[QStringLiteral("error")].toString()));

        auto selfWin = sampleWindow(static_cast<qint64>(::getpid()));
        QVERIFY(WindowCapture::perform(selfWin, QStringLiteral("computer_screenshot"), {})
                    .contains(QStringLiteral("error")));

        auto parentWin = sampleWindow(static_cast<qint64>(::getppid()));
        QVERIFY(WindowCapture::perform(parentWin, QStringLiteral("computer_screenshot"), {})
                    .contains(QStringLiteral("error")));
    }

    void rejectsProtectedAppsTerminalsAndXWayland() {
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
            const auto res = WindowCapture::perform(
                sampleWindow(12345, cls, QStringLiteral("Main")), QStringLiteral("computer_screenshot"), {});
            QVERIFY2(res[QStringLiteral("error")].toString().contains(QStringLiteral("Protected")),
                     qPrintable(cls + ": " + res[QStringLiteral("error")].toString()));
        }

        const auto secretTitle = WindowCapture::perform(
            sampleWindow(12345, QStringLiteral("org.example.App"), QStringLiteral("Enter Password")),
            QStringLiteral("computer_ocr"), {});
        QVERIFY(secretTitle[QStringLiteral("error")].toString().contains(QStringLiteral("Protected")));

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
            const auto res = WindowCapture::perform(
                sampleWindow(12345, cls, QStringLiteral("Shell")), QStringLiteral("computer_screenshot"), {});
            QVERIFY2(res[QStringLiteral("error")].toString().contains(QStringLiteral("Terminal")),
                     qPrintable(cls + ": " + res[QStringLiteral("error")].toString()));
        }

        const QStringList benign = {
            QStringLiteral("Studio"),
            QStringLiteral("FootballStats"),
            QStringLiteral("SupportDesk"),
        };
        for (const auto &cls : benign) {
            const auto res = WindowCapture::perform(
                sampleWindow(99999999, cls, QStringLiteral("Notes")), QStringLiteral("computer_screenshot"), {});
            QVERIFY(res.contains(QStringLiteral("error")));
            QVERIFY2(!res[QStringLiteral("error")].toString().contains(QStringLiteral("Protected"))
                         && !res[QStringLiteral("error")].toString().contains(QStringLiteral("Terminal")),
                     qPrintable(cls + ": " + res[QStringLiteral("error")].toString()));
        }

        auto xwayland = sampleWindow(12345);
        xwayland[QStringLiteral("xwayland")] = true;
        QVERIFY(WindowCapture::perform(xwayland, QStringLiteral("computer_screenshot"), {})[QStringLiteral("error")]
                    .toString()
                    .contains(QStringLiteral("XWayland")));

        auto missingXw = sampleWindow(12345);
        missingXw.remove(QStringLiteral("xwayland"));
        QVERIFY(WindowCapture::perform(missingXw, QStringLiteral("computer_screenshot"), {})[QStringLiteral("error")]
                    .toString()
                    .contains(QStringLiteral("XWayland")));

        for (const auto &[field, badVal] :
             QList<QPair<QString, QJsonValue>>{{QStringLiteral("mapped"), false},
                                               {QStringLiteral("hidden"), true},
                                               {QStringLiteral("visible"), false},
                                               {QStringLiteral("acceptsInput"), false}}) {
            auto w = sampleWindow(12345);
            w[field] = badVal;
            QVERIFY2(WindowCapture::perform(w, QStringLiteral("computer_screenshot"), {})
                         .contains(QStringLiteral("error")),
                     qPrintable(field));
        }
        for (const auto &requiredField : {QStringLiteral("mapped"), QStringLiteral("hidden")}) {
            auto w = sampleWindow(12345);
            w.remove(requiredField);
            QVERIFY2(WindowCapture::perform(w, QStringLiteral("computer_screenshot"), {})
                         .contains(QStringLiteral("error")),
                     qPrintable(requiredField));
        }
    }

    void verifiesProcessIdentityPinningAndOfflineFailClosed() {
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
        const qint64 startTime = proc.startTime;
        QVERIFY(startTime > 0);

        const auto wrongExe = WindowCapture::perform(
            sampleWindow(pid, QStringLiteral("example.app"), QStringLiteral("Doc"),
                         QStringLiteral("/usr/bin/false"), startTime),
            QStringLiteral("computer_screenshot"), {});
        QVERIFY2(wrongExe[QStringLiteral("error")].toString().contains(QStringLiteral("executable")),
                 qPrintable(wrongExe[QStringLiteral("error")].toString()));

        const auto wrongStart = WindowCapture::perform(
            sampleWindow(pid, QStringLiteral("example.app"), QStringLiteral("Doc"), canonicalCat, startTime + 1),
            QStringLiteral("computer_screenshot"), {});
        QVERIFY2(wrongStart[QStringLiteral("error")].toString().contains(QStringLiteral("restarted")),
                 qPrintable(wrongStart[QStringLiteral("error")].toString()));

        auto wrongWindowId = sampleWindow(pid, QStringLiteral("example.app"), QStringLiteral("Doc"),
                                          canonicalCat, startTime);
        wrongWindowId[QStringLiteral("window_id")] = QStringLiteral("forged-id");
        const auto wrongIdRes = WindowCapture::perform(wrongWindowId, QStringLiteral("computer_screenshot"), {});
        QVERIFY2(wrongIdRes[QStringLiteral("error")].toString().contains(QStringLiteral("window_id")),
                 qPrintable(wrongIdRes[QStringLiteral("error")].toString()));

        ScopedEnv env;
        env.unset("HYPRLAND_INSTANCE_SIGNATURE");
        env.unset("WAYLAND_DISPLAY");

        const auto offline = WindowCapture::perform(
            sampleWindow(pid, QStringLiteral("example.app"), QStringLiteral("Doc"), canonicalCat, startTime),
            QStringLiteral("computer_screenshot"), {});
        QVERIFY2(offline[QStringLiteral("error")].toString().contains(QStringLiteral("Wayland/Hyprland")),
                 qPrintable(offline[QStringLiteral("error")].toString()));

        env.set("HYPRLAND_INSTANCE_SIGNATURE", "isolated-hypr");
        const auto noWayland = WindowCapture::perform(
            sampleWindow(pid, QStringLiteral("example.app"), QStringLiteral("Doc"), canonicalCat, startTime),
            QStringLiteral("computer_screenshot"), {});
        QVERIFY2(noWayland[QStringLiteral("error")].toString().contains(QStringLiteral("Wayland/Hyprland")),
                 qPrintable(noWayland[QStringLiteral("error")].toString()));
    }
};

QTEST_GUILESS_MAIN(WindowCaptureTest)
#include "windowcapture_test.moc"
