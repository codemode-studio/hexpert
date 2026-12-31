#include "helperprocess.h"
#include "appfocus.h"
#include "apps.h"
#include "windowdriver.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

constexpr const char *kRecordFifoEnv = "HEXPERT_APPFOCUS_TEST_FIFO";

bool writeFileAtomic(const QString &path, const QByteArray &data, mode_t mode = 0644) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    const auto tmp = path + QStringLiteral(".tmp.%1").arg(::getpid());
    QFile f(tmp);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    if (f.write(data) != data.size())
        return false;
    f.close();
    if (::chmod(QFile::encodeName(tmp).constData(), mode) != 0) {
        QFile::remove(tmp);
        return false;
    }
    return ::rename(QFile::encodeName(tmp).constData(), QFile::encodeName(path).constData()) == 0;
}

bool copySelfAs(const QString &dst) {
    if (!QDir().mkpath(QFileInfo(dst).absolutePath()))
        return false;
    const auto self = QFileInfo(QStringLiteral("/proc/self/exe")).canonicalFilePath();
    if (self.isEmpty())
        return false;
    const auto tmp = dst + QStringLiteral(".tmp.%1").arg(::getpid());
    QFile::remove(tmp);
    if (!QFile::copy(self, tmp))
        return false;
    if (::chmod(QFile::encodeName(tmp).constData(), 0755) != 0) {
        QFile::remove(tmp);
        return false;
    }
    return ::rename(QFile::encodeName(tmp).constData(), QFile::encodeName(dst).constData()) == 0;
}

struct LaunchFifo {
    QString path;
    int readFd = -1;

    bool create(const QString &fifoPath) {
        close();
        path = fifoPath;
        QFile::remove(path);
        if (::mkfifo(QFile::encodeName(path).constData(), 0600) != 0)
            return false;
        readFd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NONBLOCK);
        return readFd >= 0;
    }

    bool readEvent(QJsonObject &out, int timeoutMs = 2000) {
        out = {};
        if (readFd < 0)
            return false;
        QByteArray buf;
        while (!buf.contains('\n')) {
            struct pollfd pfd { readFd, POLLIN, 0 };
            const int rc = ::poll(&pfd, 1, timeoutMs);
            if (rc <= 0)
                return false;
            if (pfd.revents & POLLIN) {
                char chunk[4096];
                const ssize_t n = ::read(readFd, chunk, sizeof(chunk));
                if (n > 0)
                    buf.append(chunk, static_cast<qsizetype>(n));
                else if (n == 0)
                    break;
            } else if (pfd.revents & (POLLERR | POLLNVAL)) {
                return false;
            }
        }
        const auto nl = buf.indexOf('\n');
        const auto line = nl >= 0 ? buf.left(nl) : buf;
        const auto doc = QJsonDocument::fromJson(line);
        if (!doc.isObject())
            return false;
        out = doc.object();
        return true;
    }

    bool hasPendingData() const {
        if (readFd < 0)
            return false;
        struct pollfd pfd { readFd, POLLIN, 0 };
        return ::poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN);
    }

    void close() {
        if (readFd >= 0) {
            ::close(readFd);
            readFd = -1;
        }
        if (!path.isEmpty()) {
            QFile::remove(path);
            path.clear();
        }
    }

    ~LaunchFifo() { close(); }
};

QJsonObject sampleWindow(qint64 pid, const QString &cls, const QString &title, const QString &address,
                         int focusHistory = 0) {
    return {
        {QStringLiteral("address"), address},
        {QStringLiteral("pid"), pid},
        {QStringLiteral("class"), cls},
        {QStringLiteral("initialClass"), cls},
        {QStringLiteral("title"), title},
        {QStringLiteral("mapped"), true},
        {QStringLiteral("hidden"), false},
        {QStringLiteral("xwayland"), false},
        {QStringLiteral("acceptsInput"), true},
        {QStringLiteral("focusHistoryID"), focusHistory},
    };
}

} // namespace

class AppFocusTest : public QObject {
    Q_OBJECT

    QString m_root;
    QString m_binDir;
    QString m_appsDir;
    QString m_configDir;
    QString m_hyprDir;
    QString m_clientsFile;
    QString m_activeFile;

    QString m_notesBin;
    QString m_otherBin;
    QString m_browserBin;
    QString m_browserBBin;
    QString m_dupABin;
    QString m_dupBBin;
    QString m_brokenPathBin;

    bool writeDesktop(const QString &file, const QString &body) const {
        return writeFileAtomic(m_appsDir + QLatin1Char('/') + file,
                               (QStringLiteral("[Desktop Entry]\nType=Application\n") + body).toUtf8(), 0644);
    }

    bool setDefaultBrowser(const QString &httpsDesktopId, const QString &httpDesktopId = {}) const {
        const auto httpId = httpDesktopId.isEmpty() ? httpsDesktopId : httpDesktopId;
        QByteArray content = "[Default Applications]\n";
        if (!httpsDesktopId.isEmpty())
            content += "x-scheme-handler/https=" + httpsDesktopId.toUtf8() + "\n";
        if (!httpId.isEmpty())
            content += "x-scheme-handler/http=" + httpId.toUtf8() + "\n";
        return writeFileAtomic(m_configDir + QStringLiteral("/mimeapps.list"), content, 0644);
    }

    bool setWindows(const QJsonArray &clients, const QJsonObject &active = {}) const {
        return writeFileAtomic(m_clientsFile, QJsonDocument(clients).toJson(QJsonDocument::Compact))
            && writeFileAtomic(m_activeFile, QJsonDocument(active).toJson(QJsonDocument::Compact));
    }

    QJsonObject autonomousPolicy() const {
        return {
            {QStringLiteral("enabled"), true},
            {QStringLiteral("autonomy"), QStringLiteral("autonomous")},
            {QStringLiteral("allowInteraction"), true},
        };
    }

    QJsonObject supervisedPolicy(const QJsonArray &allowed) const {
        return {
            {QStringLiteral("enabled"), true},
            {QStringLiteral("autonomy"), QStringLiteral("supervised")},
            {QStringLiteral("allowedApps"), allowed},
            {QStringLiteral("allowInteraction"), true},
        };
    }

private slots:
    void initTestCase() {
        m_root = QString::fromLocal8Bit(qgetenv("HOME"));
        QVERIFY(!m_root.isEmpty());
        m_binDir = m_root + QStringLiteral("/bin");
        m_appsDir = m_root + QStringLiteral("/share/applications");
        m_configDir = m_root + QStringLiteral("/config");
        m_hyprDir = m_root + QStringLiteral("/hyprbin");
        m_clientsFile = m_root + QStringLiteral("/clients.json");
        m_activeFile = m_root + QStringLiteral("/active.json");

        QVERIFY(QDir().mkpath(m_binDir));
        QVERIFY(QDir().mkpath(m_appsDir));
        QVERIFY(QDir().mkpath(m_configDir));
        QVERIFY(QDir().mkpath(m_hyprDir));

        m_notesBin = m_binDir + QStringLiteral("/fake-notes");
        m_otherBin = m_binDir + QStringLiteral("/fake-other");
        m_browserBin = m_binDir + QStringLiteral("/fake-browser");
        m_browserBBin = m_binDir + QStringLiteral("/fake-browser-b");
        m_dupABin = m_binDir + QStringLiteral("/fake-dup-a");
        m_dupBBin = m_binDir + QStringLiteral("/fake-dup-b");
        m_brokenPathBin = m_binDir + QStringLiteral("/fake-broken-path");
        const auto noUriBin = m_binDir + QStringLiteral("/fake-nouri-browser");
        const auto noCatBin = m_binDir + QStringLiteral("/fake-nocat-browser");
        const auto httpOnlyBin = m_binDir + QStringLiteral("/fake-httponly-browser");
        const auto scriptBin = m_binDir + QStringLiteral("/fake-script-browser");
        const auto alacrittyBin = m_binDir + QStringLiteral("/alacritty");
        const auto termCatBin = m_binDir + QStringLiteral("/fake-box");

        for (const auto &bin : {m_notesBin, m_otherBin, m_browserBin, m_browserBBin, m_dupABin, m_dupBBin,
                                m_brokenPathBin, noUriBin, noCatBin, httpOnlyBin, alacrittyBin, termCatBin}) {
            QVERIFY(copySelfAs(bin));
        }
        QVERIFY(writeFileAtomic(scriptBin, "#!/bin/sh\nexit 0\n", 0755));

        const auto fakeHyprctl = m_hyprDir + QStringLiteral("/hyprctl");
        QVERIFY(writeFileAtomic(
            fakeHyprctl,
            "#!/bin/sh\n"
            "if [ \"$2\" = \"clients\" ]; then /usr/bin/cat \"" + m_clientsFile.toUtf8() + "\"; exit 0; fi\n"
            "if [ \"$2\" = \"activewindow\" ]; then /usr/bin/cat \"" + m_activeFile.toUtf8() + "\"; exit 0; fi\n"
            "exit 1\n",
            0755));
        QVERIFY(setWindows({}));

        QVERIFY(writeDesktop(QStringLiteral("org.example.Notes.desktop"),
                             QStringLiteral("Name=Example Notes\nExec=%1 %U\nStartupWMClass=ExampleNotes\n").arg(m_notesBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.Other.desktop"),
                             QStringLiteral("Name=Other App\nExec=%1\nStartupWMClass=OtherApp\n").arg(m_otherBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.Browser.desktop"),
                             QStringLiteral("Name=Example Browser\nExec=%1 --new-tab %U\nStartupWMClass=ExampleBrowser\n"
                                            "Categories=Network;WebBrowser;\n"
                                            "MimeType=text/html;x-scheme-handler/http;x-scheme-handler/https;\n")
                                 .arg(m_browserBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.BrowserB.desktop"),
                             QStringLiteral("Name=Second Browser\nExec=/usr/bin/env TEST_TAG=1 %1 %u\nStartupWMClass=SecondBrowser\n"
                                            "DBusActivatable=true\n"
                                            "Categories=Network;WebBrowser;\n"
                                            "MimeType=x-scheme-handler/http;x-scheme-handler/https;\n")
                                 .arg(m_browserBBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.DupA.desktop"),
                             QStringLiteral("Name=Duplicate App\nExec=%1\nStartupWMClass=DupA\n").arg(m_dupABin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.DupB.desktop"),
                             QStringLiteral("Name=Duplicate App\nExec=%1\nStartupWMClass=DupB\n").arg(m_dupBBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.BrokenPath.desktop"),
                             QStringLiteral("Name=Broken Path App\nExec=%1\nPath=%2/does-not-exist\nStartupWMClass=BrokenPath\n")
                                 .arg(m_brokenPathBin, m_root)));

        // Non-browser / incomplete browser entries
        QVERIFY(writeDesktop(QStringLiteral("org.example.NoUriBrowser.desktop"),
                             QStringLiteral("Name=No URI Browser\nExec=%1 %F\nStartupWMClass=NoUriBrowser\n"
                                            "Categories=Network;WebBrowser;\n"
                                            "MimeType=x-scheme-handler/http;x-scheme-handler/https;\n")
                                 .arg(noUriBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.EscapedUriBrowser.desktop"),
                             QStringLiteral("Name=Escaped URI Browser\nExec=%1 %%u\nStartupWMClass=EscapedUriBrowser\n"
                                            "Categories=Network;WebBrowser;\n"
                                            "MimeType=x-scheme-handler/http;x-scheme-handler/https;\n")
                                 .arg(noUriBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.NoCatBrowser.desktop"),
                             QStringLiteral("Name=No Category Browser\nExec=%1 %U\nStartupWMClass=NoCatBrowser\n"
                                            "Categories=Utility;\n"
                                            "MimeType=x-scheme-handler/http;x-scheme-handler/https;\n")
                                 .arg(noCatBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.HttpOnlyBrowser.desktop"),
                             QStringLiteral("Name=HTTP Only Browser\nExec=%1 %U\nStartupWMClass=HttpOnlyBrowser\n"
                                            "Categories=Network;WebBrowser;\n"
                                            "MimeType=x-scheme-handler/http;\n")
                                 .arg(httpOnlyBin)));

        // Protected, terminal, script, shell, dangerous env, hidden entries
        QVERIFY(writeDesktop(QStringLiteral("org.keepassxc.KeePassXC.desktop"),
                             QStringLiteral("Name=KeePassXC\nExec=%1\n").arg(m_notesBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.Vault.desktop"),
                             QStringLiteral("Name=Password Manager\nExec=%1\n").arg(m_notesBin)));
        QVERIFY(writeDesktop(QStringLiteral("hexpert.desktop"),
                             QStringLiteral("Name=Hexpert\nExec=%1\n").arg(m_notesBin)));
        QVERIFY(writeDesktop(QStringLiteral("Alacritty.desktop"),
                             QStringLiteral("Name=Alacritty\nExec=%1\nCategories=System;TerminalEmulator;\n").arg(alacrittyBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.TermCat.desktop"),
                             QStringLiteral("Name=Custom Box\nExec=%1\nCategories=System;TerminalEmulator;\n").arg(termCatBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.TermFlag.desktop"),
                             QStringLiteral("Name=CLI Tool\nExec=%1\nTerminal=true\n").arg(m_otherBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.ShellApp.desktop"),
                             QStringLiteral("Name=Shell App\nExec=/bin/sh -c '%1'\n").arg(m_notesBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.ScriptBrowser.desktop"),
                             QStringLiteral("Name=Script Browser\nExec=%1 %U\nCategories=Network;WebBrowser;\n"
                                            "MimeType=x-scheme-handler/http;x-scheme-handler/https;\n")
                                 .arg(scriptBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.PreloadApp.desktop"),
                             QStringLiteral("Name=Preload App\nExec=/usr/bin/env LD_PRELOAD=/lib/x.so %1\n").arg(m_notesBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.Hidden.desktop"),
                             QStringLiteral("Name=Hidden App\nExec=%1\nNoDisplay=true\n").arg(m_notesBin)));

        QVERIFY(setDefaultBrowser(QStringLiteral("org.example.Browser.desktop")));
    }

    void rejectsInvalidPolicyAndArgs() {
        const QJsonObject validApp{{QStringLiteral("app"), QStringLiteral("Example Notes")}};
        QVERIFY(AppFocus::resolve({}, validApp).contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve({{QStringLiteral("enabled"), false}, {QStringLiteral("autonomy"), QStringLiteral("autonomous")}, {QStringLiteral("allowInteraction"), true}}, validApp)
                    .contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve({{QStringLiteral("enabled"), true}, {QStringLiteral("autonomy"), QStringLiteral("autonomous")}, {QStringLiteral("allowInteraction"), false}}, validApp)
                    .contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve({{QStringLiteral("enabled"), true}, {QStringLiteral("autonomy"), QStringLiteral("bogus")}, {QStringLiteral("allowInteraction"), true}}, validApp)
                    .contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve(supervisedPolicy({}), validApp).contains(QStringLiteral("error")));

        const auto policy = autonomousPolicy();
        QVERIFY(AppFocus::resolve(policy, {}).contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve(policy, {{QStringLiteral("window_id"), QStringLiteral("win-1")}}).contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve(policy, {{QStringLiteral("window_id"), QStringLiteral("win-1")}, {QStringLiteral("app"), QStringLiteral("Example Notes")}})
                    .contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve(policy, {{QStringLiteral("window_id"), QStringLiteral("win-1")}, {QStringLiteral("url"), QStringLiteral("https://example.com")}})
                    .contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve(policy, {{QStringLiteral("app"), QStringLiteral("Example Notes")}, {QStringLiteral("extra"), true}})
                    .contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve(policy, {{QStringLiteral("app"), QString{}}}).contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve(policy, {{QStringLiteral("app"), QStringLiteral("   ")}}).contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve(policy, {{QStringLiteral("app"), 42}}).contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve(policy, {{QStringLiteral("app"), QStringLiteral("Example\nNotes")}}).contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve(policy, {{QStringLiteral("app"), QString(256, QLatin1Char('a'))}}).contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve(policy, {{QStringLiteral("url"), QString{}}}).contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve(policy, {{QStringLiteral("url"), 123}}).contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve(policy, {{QStringLiteral("app"), QStringLiteral("Example Browser")}, {QStringLiteral("url"), QString{}}})
                    .contains(QStringLiteral("error")));
    }

    void validatesUrlsStrictly() {
        const auto policy = autonomousPolicy();
        const QStringList rejected = {
            QStringLiteral("example.com"),
            QStringLiteral("http:example.com"),
            QStringLiteral("https:/example.com"),
            QStringLiteral("https:///path"),
            QStringLiteral("https://"),
            QStringLiteral("https://:443/path"),
            QStringLiteral("file:///etc/passwd"),
            QStringLiteral("javascript:alert(1)"),
            QStringLiteral("data:text/html,hello"),
            QStringLiteral("ftp://example.com/file"),
            QStringLiteral("chrome://settings"),
            QStringLiteral("about:blank"),
            QStringLiteral("mailto:user@example.com"),
            QStringLiteral("https://user:pass@example.com"),
            QStringLiteral("https://user@example.com"),
            QStringLiteral("https://:pass@example.com"),
            QStringLiteral("https://@example.com"),
            QStringLiteral("https://:@example.com"),
            QStringLiteral("https://example.com@evil.com/path"),
            QStringLiteral("https://evil.com\\@example.com"),
            QStringLiteral("https://example.com\\path"),
            QStringLiteral("https://example.com/<script>"),
            QStringLiteral("https://example.com/`id`"),
            QStringLiteral("https://example.com/\"quoted\""),
            QStringLiteral("https://example.com/a b"),
            QStringLiteral(" https://example.com"),
            QStringLiteral("https://example.com "),
            QStringLiteral("https://example.com\n--evil"),
            QStringLiteral("https://example.com/%00"),
            QStringLiteral("https://example.com:0/"),
            QStringLiteral("https://example.com:99999/"),
            QStringLiteral("https://example.com:abc/"),
            QStringLiteral("--incognito"),
            QStringLiteral("https://example.com/caf\u00e9"),
            QStringLiteral("https://example.com/") + QString(4100, QLatin1Char('a')),
        };
        for (const auto &bad : rejected) {
            const auto res = AppFocus::resolve(policy, {{QStringLiteral("url"), bad}});
            QVERIFY2(res.contains(QStringLiteral("error")), qPrintable(QStringLiteral("Expected reject: ") + bad));
        }

        const QList<QPair<QString, QString>> accepted = {
            {QStringLiteral("https://example.com"), QStringLiteral("https://example.com")},
            {QStringLiteral("HTTPS://EXAMPLE.COM/Path?a=1&b=2#frag"), QStringLiteral("https://example.com/Path?a=1&b=2#frag")},
            {QStringLiteral("https://example.com/@user?email=a@b.com"), QStringLiteral("https://example.com/@user?email=a@b.com")},
            {QStringLiteral("http://127.0.0.1:8080/dashboard"), QStringLiteral("http://127.0.0.1:8080/dashboard")},
            {QStringLiteral("http://[::1]:8080/test"), QStringLiteral("http://[::1]:8080/test")},
        };
        for (const auto &[input, expected] : accepted) {
            const auto res = AppFocus::resolve(policy, {{QStringLiteral("url"), input}});
            QVERIFY2(!res.contains(QStringLiteral("error")), qPrintable(input + ": " + res[QStringLiteral("error")].toString()));
            QVERIFY(!res.contains(QStringLiteral("window_id")));
            QCOMPARE(res[QStringLiteral("url")].toString(), expected);
            QCOMPARE(res[QStringLiteral("desktopId")].toString(), QStringLiteral("org.example.Browser.desktop"));
        }
    }

    void focusesUniqueOpenAppAndRejectsAmbiguousOpenWindows() {
        QProcess proc;
        proc.start(m_notesBin, {QStringLiteral("--hold")});
        QVERIFY(running(proc));
        const auto stopProc = qScopeGuard([&] {
            proc.closeWriteChannel();
            if (!proc.waitForFinished(500)) {
                proc.kill();
                proc.waitForFinished(500);
            }
            setWindows({});
        });

        const auto win1 = sampleWindow(proc.processId(), QStringLiteral("ExampleNotes"),
                                       QStringLiteral("Draft 1"), QStringLiteral("0x2001"), 0);
        const auto win2 = sampleWindow(proc.processId(), QStringLiteral("ExampleNotes"),
                                       QStringLiteral("Draft 2"), QStringLiteral("0x2002"), 1);

        const auto policy = supervisedPolicy({QStringLiteral("org.example.Notes.desktop")});

        // Single open window -> returns unmodified allowed target from Apps().targets(policy).
        QVERIFY(setWindows({win1}, win1));
        const auto expectedTargets = Apps().targets(policy);
        QCOMPARE(expectedTargets.size(), 1);

        const auto byId = AppFocus::resolve(policy, {{QStringLiteral("app"), QStringLiteral("org.example.Notes.desktop")}});
        QCOMPARE(byId, expectedTargets.first());
        QVERIFY(!byId[QStringLiteral("window_id")].toString().isEmpty());
        QCOMPARE(byId[QStringLiteral("app")].toString(), QStringLiteral("Example Notes"));

        const auto byName = AppFocus::resolve(policy, {{QStringLiteral("app"), QStringLiteral("example notes")}});
        QCOMPARE(byName, expectedTargets.first());

        // Existing open target must not be accepted by AppFocus::launch.
        const auto launchExisting = AppFocus::launch(policy, byId, {{QStringLiteral("app"), QStringLiteral("Example Notes")}});
        QVERIFY(launchExisting.contains(QStringLiteral("error")));

        // Two open windows of the same app -> ambiguous error.
        QVERIFY(setWindows({win1, win2}, win1));
        const auto ambig = AppFocus::resolve(policy, {{QStringLiteral("app"), QStringLiteral("Example Notes")}});
        QVERIFY(ambig.contains(QStringLiteral("error")));

        // Zero open windows -> pinned launch record without window_id.
        QVERIFY(setWindows({}));
        const auto pinned = AppFocus::resolve(policy, {{QStringLiteral("app"), QStringLiteral("Example Notes")}});
        QVERIFY(!pinned.contains(QStringLiteral("error")));
        QVERIFY(!pinned.contains(QStringLiteral("window_id")));
        QVERIFY(!pinned.contains(QStringLiteral("url")));
        QCOMPARE(pinned[QStringLiteral("app")].toString(), QStringLiteral("Example Notes"));
        QCOMPARE(pinned[QStringLiteral("desktopId")].toString(), QStringLiteral("org.example.Notes.desktop"));
        QVERIFY(!pinned[QStringLiteral("desktopFile")].toString().isEmpty());
        QVERIFY(!pinned[QStringLiteral("desktopSha256")].toString().isEmpty());
        QVERIFY(!pinned[QStringLiteral("executable")].toString().isEmpty());
        QVERIFY(!pinned[QStringLiteral("executableStat")].toString().isEmpty());

        // Spoofed window (wrong executable behind matching class) must not hijack an installed app in autonomous mode.
        QProcess spoofProc;
        spoofProc.start(m_otherBin, {QStringLiteral("--hold")});
        QVERIFY(running(spoofProc));
        const auto stopSpoof = qScopeGuard([&] {
            spoofProc.closeWriteChannel();
            if (!spoofProc.waitForFinished(500)) {
                spoofProc.kill();
                spoofProc.waitForFinished(500);
            }
            setWindows({});
        });
        const auto spoofWin = sampleWindow(spoofProc.processId(), QStringLiteral("ExampleNotes"),
                                           QStringLiteral("Spoofed"), QStringLiteral("0x2009"), 0);
        QVERIFY(setWindows({spoofWin}, spoofWin));
        const auto notHijacked = AppFocus::resolve(autonomousPolicy(), {{QStringLiteral("app"), QStringLiteral("Example Notes")}});
        QVERIFY(!notHijacked.contains(QStringLiteral("error")));
        QVERIFY(!notHijacked.contains(QStringLiteral("window_id")));
        QCOMPARE(notHijacked[QStringLiteral("desktopId")].toString(), QStringLiteral("org.example.Notes.desktop"));
    }

    void enforcesPolicyProtectionsAndNameMatching() {
        const auto sup = supervisedPolicy({QStringLiteral("org.example.Notes.desktop")});
        QVERIFY(!AppFocus::resolve(sup, {{QStringLiteral("app"), QStringLiteral("Example Notes")}}).contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve(sup, {{QStringLiteral("app"), QStringLiteral("Other App")}}).contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve(sup, {{QStringLiteral("url"), QStringLiteral("https://example.com")}}).contains(QStringLiteral("error")));

        const auto supWithBrowser = supervisedPolicy({QStringLiteral("org.example.Browser.desktop")});
        const auto allowedUrl = AppFocus::resolve(supWithBrowser, {{QStringLiteral("url"), QStringLiteral("https://example.com")}});
        QVERIFY(!allowedUrl.contains(QStringLiteral("error")));
        QCOMPARE(allowedUrl[QStringLiteral("desktopId")].toString(), QStringLiteral("org.example.Browser.desktop"));

        const auto autoPol = autonomousPolicy();
        const QStringList blockedApps = {
            QStringLiteral("org.keepassxc.KeePassXC.desktop"),
            QStringLiteral("KeePassXC"),
            QStringLiteral("org.example.Vault.desktop"),
            QStringLiteral("Password Manager"),
            QStringLiteral("hexpert.desktop"),
            QStringLiteral("Hexpert"),
            QStringLiteral("Alacritty.desktop"),
            QStringLiteral("Alacritty"),
            QStringLiteral("org.example.TermCat.desktop"),
            QStringLiteral("Custom Box"),
            QStringLiteral("org.example.TermFlag.desktop"),
            QStringLiteral("CLI Tool"),
            QStringLiteral("org.example.ShellApp.desktop"),
            QStringLiteral("Shell App"),
            QStringLiteral("org.example.PreloadApp.desktop"),
            QStringLiteral("Preload App"),
            QStringLiteral("org.example.Hidden.desktop"),
            QStringLiteral("Hidden App"),
            QStringLiteral("Example"),
            QStringLiteral("Notes"),
            QStringLiteral("Nonexistent App"),
        };
        for (const auto &name : blockedApps) {
            const auto res = AppFocus::resolve(autoPol, {{QStringLiteral("app"), name}});
            QVERIFY2(res.contains(QStringLiteral("error")), qPrintable(QStringLiteral("Expected block: ") + name));
        }

        // Hand-edited supervised allowedApps with unsafe IDs still stay blocked.
        const auto unsafeSup = supervisedPolicy({
            QStringLiteral("org.keepassxc.KeePassXC.desktop"),
            QStringLiteral("Alacritty.desktop"),
            QStringLiteral("org.example.ShellApp.desktop"),
            QStringLiteral("org.example.PreloadApp.desktop"),
        });
        QVERIFY(AppFocus::resolve(unsafeSup, {{QStringLiteral("app"), QStringLiteral("Alacritty.desktop")}}).contains(QStringLiteral("error")));
        QVERIFY(AppFocus::resolve(unsafeSup, {{QStringLiteral("app"), QStringLiteral("org.example.PreloadApp.desktop")}}).contains(QStringLiteral("error")));

        // Ambiguous display name fails; exact desktop ID succeeds.
        QVERIFY(AppFocus::resolve(autoPol, {{QStringLiteral("app"), QStringLiteral("Duplicate App")}}).contains(QStringLiteral("error")));
        const auto exactDup = AppFocus::resolve(autoPol, {{QStringLiteral("app"), QStringLiteral("org.example.DupA.desktop")}});
        QVERIFY(!exactDup.contains(QStringLiteral("error")));
        QCOMPARE(exactDup[QStringLiteral("desktopId")].toString(), QStringLiteral("org.example.DupA.desktop"));
    }

    void enforcesBrowserCapabilityAndDefaultSelection() {
        const auto policy = autonomousPolicy();
        const QString url = QStringLiteral("https://example.com/docs");

        // Non-browser and incomplete browser entries cannot be used with url.
        for (const auto &app : {
                 QStringLiteral("org.example.Notes.desktop"),
                 QStringLiteral("Example Notes"),
                 QStringLiteral("org.example.NoUriBrowser.desktop"),
                 QStringLiteral("org.example.EscapedUriBrowser.desktop"),
                 QStringLiteral("org.example.NoCatBrowser.desktop"),
                 QStringLiteral("org.example.HttpOnlyBrowser.desktop"),
             }) {
            const auto res = AppFocus::resolve(policy, {{QStringLiteral("app"), app}, {QStringLiteral("url"), url}});
            QVERIFY2(res.contains(QStringLiteral("error")), qPrintable(QStringLiteral("Expected reject for url+app: ") + app));
        }

        // Even when the browser already has an open window, passing url produces a pinned launch record (no window_id).
        QProcess browserProc;
        browserProc.start(m_browserBin, {QStringLiteral("--hold")});
        QVERIFY(running(browserProc));
        const auto cleanup = qScopeGuard([&] {
            browserProc.closeWriteChannel();
            if (!browserProc.waitForFinished(500)) {
                browserProc.kill();
                browserProc.waitForFinished(500);
            }
            setWindows({});
            setDefaultBrowser(QStringLiteral("org.example.Browser.desktop"));
        });
        const auto browserWin = sampleWindow(browserProc.processId(), QStringLiteral("ExampleBrowser"),
                                             QStringLiteral("Home"), QStringLiteral("0x3001"), 0);
        QVERIFY(setWindows({browserWin}, browserWin));

        const auto urlWhileOpen = AppFocus::resolve(policy, {{QStringLiteral("url"), url}});
        QVERIFY(!urlWhileOpen.contains(QStringLiteral("error")));
        QVERIFY(!urlWhileOpen.contains(QStringLiteral("window_id")));
        QCOMPARE(urlWhileOpen[QStringLiteral("desktopId")].toString(), QStringLiteral("org.example.Browser.desktop"));
        QCOMPARE(urlWhileOpen[QStringLiteral("url")].toString(), url);

        // Explicit browser overrides default.
        const auto explicitBrowser = AppFocus::resolve(policy, {{QStringLiteral("app"), QStringLiteral("Second Browser")}, {QStringLiteral("url"), url}});
        QVERIFY(!explicitBrowser.contains(QStringLiteral("error")));
        QCOMPARE(explicitBrowser[QStringLiteral("desktopId")].toString(), QStringLiteral("org.example.BrowserB.desktop"));
        QCOMPARE(explicitBrowser[QStringLiteral("app")].toString(), QStringLiteral("Second Browser"));

        // Unsafe default browser must fail cleanly without falling back to another browser.
        QVERIFY(setDefaultBrowser(QStringLiteral("org.example.NoCatBrowser.desktop")));
        QVERIFY(AppFocus::resolve(policy, {{QStringLiteral("url"), url}}).contains(QStringLiteral("error")));

        // Most browsers start through a script.
        QVERIFY(setDefaultBrowser(QStringLiteral("org.example.ScriptBrowser.desktop")));
        QCOMPARE(AppFocus::resolve(policy, {{QStringLiteral("url"), url}})["desktopId"].toString(), QStringLiteral("org.example.ScriptBrowser.desktop"));
    }

    void launchesVerifiedAppAndUrlsViaGioWithoutShell() {
        LaunchFifo fifo;
        QVERIFY(fifo.create(m_root + QStringLiteral("/launch.fifo")));
        qputenv(kRecordFifoEnv, fifo.path.toLocal8Bit());
        const auto unsetFifo = qScopeGuard([] { qunsetenv(kRecordFifoEnv); });

        const auto sup = supervisedPolicy({
            QStringLiteral("org.example.Notes.desktop"),
            QStringLiteral("org.example.Browser.desktop"),
            QStringLiteral("org.example.BrowserB.desktop"),
        });

        // 1. App-only launch.
        const QJsonObject appArgs{{QStringLiteral("app"), QStringLiteral("Example Notes")}};
        const auto approvedApp = AppFocus::resolve(sup, appArgs);
        QVERIFY(!approvedApp.contains(QStringLiteral("error")));
        QVERIFY(!approvedApp.contains(QStringLiteral("window_id")));

        const auto appReply = AppFocus::launch(sup, approvedApp, appArgs);
        QCOMPARE(appReply, QJsonObject({
            {QStringLiteral("ok"), true},
            {QStringLiteral("status"), QStringLiteral("launched")},
            {QStringLiteral("app_id"), QStringLiteral("org.example.Notes.desktop")},
        }));
        QJsonObject appEvent;
        QVERIFY(fifo.readEvent(appEvent));
        QCOMPARE(appEvent[QStringLiteral("argv")].toArray(), QJsonArray{m_notesBin});

        // 2. Default browser URL launch with shell metacharacters (&, #) safely passed as a single argv element.
        const QString url = QStringLiteral("https://example.com/search?a=1&b=2#top");
        const QJsonObject urlArgs{{QStringLiteral("url"), url}};
        const auto approvedUrl = AppFocus::resolve(sup, urlArgs);
        QVERIFY(!approvedUrl.contains(QStringLiteral("error")));
        QCOMPARE(approvedUrl[QStringLiteral("url")].toString(), url);

        const auto urlReply = AppFocus::launch(sup, approvedUrl, urlArgs);
        QCOMPARE(urlReply, QJsonObject({
            {QStringLiteral("ok"), true},
            {QStringLiteral("status"), QStringLiteral("launched")},
            {QStringLiteral("app_id"), QStringLiteral("org.example.Browser.desktop")},
        }));
        QJsonObject urlEvent;
        QVERIFY(fifo.readEvent(urlEvent));
        QCOMPARE(urlEvent[QStringLiteral("argv")].toArray(),
                 QJsonArray({m_browserBin, QStringLiteral("--new-tab"), url}));

        // 3. Explicit browser with DBusActivatable=true and safe env wrapper spawns verified Exec directly.
        const QString localUrl = QStringLiteral("http://127.0.0.1:8080/page");
        const QJsonObject explicitArgs{
            {QStringLiteral("app"), QStringLiteral("org.example.BrowserB.desktop")},
            {QStringLiteral("url"), localUrl},
        };
        const auto approvedB = AppFocus::resolve(sup, explicitArgs);
        QVERIFY(!approvedB.contains(QStringLiteral("error")));

        const auto replyB = AppFocus::launch(sup, approvedB, explicitArgs);
        QCOMPARE(replyB, QJsonObject({
            {QStringLiteral("ok"), true},
            {QStringLiteral("status"), QStringLiteral("launched")},
            {QStringLiteral("app_id"), QStringLiteral("org.example.BrowserB.desktop")},
        }));
        QJsonObject eventB;
        QVERIFY(fifo.readEvent(eventB));
        QCOMPARE(eventB[QStringLiteral("argv")].toArray(), QJsonArray({m_browserBBin, localUrl}));
        QCOMPARE(eventB[QStringLiteral("tag")].toString(), QStringLiteral("1"));
    }

    void rejectsSubstitutionsTamperingAndMidflightChanges() {
        LaunchFifo fifo;
        QVERIFY(fifo.create(m_root + QStringLiteral("/tamper.fifo")));
        qputenv(kRecordFifoEnv, fifo.path.toLocal8Bit());
        const auto cleanup = qScopeGuard([&] {
            qunsetenv(kRecordFifoEnv);
            setWindows({});
            setDefaultBrowser(QStringLiteral("org.example.Browser.desktop"));
        });

        const auto policy = autonomousPolicy();
        const QJsonObject notesArgs{{QStringLiteral("app"), QStringLiteral("org.example.Notes.desktop")}};
        const auto approvedNotes = AppFocus::resolve(policy, notesArgs);
        QVERIFY(!approvedNotes.contains(QStringLiteral("error")));

        // 1. Tampered approval records fail without spawning.
        auto badHash = approvedNotes;
        badHash[QStringLiteral("desktopSha256")] = QString(64, QLatin1Char('0'));
        QVERIFY(AppFocus::launch(policy, badHash, notesArgs).contains(QStringLiteral("error")));

        auto badStat = approvedNotes;
        badStat[QStringLiteral("executableStat")] = QStringLiteral("0:0:0:0.0:0.0");
        QVERIFY(AppFocus::launch(policy, badStat, notesArgs).contains(QStringLiteral("error")));

        auto extraField = approvedNotes;
        extraField[QStringLiteral("unexpected")] = QStringLiteral("x");
        QVERIFY(AppFocus::launch(policy, extraField, notesArgs).contains(QStringLiteral("error")));

        QVERIFY(AppFocus::launch(policy, {}, notesArgs).contains(QStringLiteral("error")));
        QVERIFY(AppFocus::launch(policy, {{QStringLiteral("error"), QStringLiteral("nope")}}, notesArgs).contains(QStringLiteral("error")));

        // 2. Mismatched args fail.
        QVERIFY(AppFocus::launch(policy, approvedNotes, {{QStringLiteral("app"), QStringLiteral("org.example.Other.desktop")}})
                    .contains(QStringLiteral("error")));

        // 3. Policy revoked before launch fails.
        QVERIFY(AppFocus::launch(supervisedPolicy({QStringLiteral("org.example.Other.desktop")}), approvedNotes, notesArgs)
                    .contains(QStringLiteral("error")));

        // 4. Window appears for app-only launch between resolve and launch -> launch refuses.
        {
            QProcess proc;
            proc.start(m_notesBin, {QStringLiteral("--hold")});
            QVERIFY(running(proc));
            const auto stopProc = qScopeGuard([&] {
                proc.closeWriteChannel();
                if (!proc.waitForFinished(500)) {
                    proc.kill();
                    proc.waitForFinished(500);
                }
                setWindows({});
            });
            const auto win = sampleWindow(proc.processId(), QStringLiteral("ExampleNotes"),
                                          QStringLiteral("Appeared"), QStringLiteral("0x4001"), 0);
            QVERIFY(setWindows({win}, win));
            QVERIFY(AppFocus::launch(policy, approvedNotes, notesArgs).contains(QStringLiteral("error")));
        }

        // 5. Desktop file modified after approval -> desktopSha256 mismatch rejects launch.
        const auto restoreNotesDesktop = qScopeGuard([&] {
            writeDesktop(QStringLiteral("org.example.Notes.desktop"),
                         QStringLiteral("Name=Example Notes\nExec=%1 %U\nStartupWMClass=ExampleNotes\n").arg(m_notesBin));
        });
        QVERIFY(writeDesktop(QStringLiteral("org.example.Notes.desktop"),
                             QStringLiteral("Name=Example Notes\nExec=%1 --tampered %U\nStartupWMClass=ExampleNotes\n").arg(m_notesBin)));
        QVERIFY(AppFocus::launch(policy, approvedNotes, notesArgs).contains(QStringLiteral("error")));

        // 6. Executable replaced on disk after approval -> executableStat mismatch rejects launch.
        const QJsonObject otherArgs{{QStringLiteral("app"), QStringLiteral("org.example.Other.desktop")}};
        const auto approvedOther = AppFocus::resolve(policy, otherArgs);
        QVERIFY(!approvedOther.contains(QStringLiteral("error")));
        QVERIFY(copySelfAs(m_otherBin));
        QVERIFY(AppFocus::launch(policy, approvedOther, otherArgs).contains(QStringLiteral("error")));

        // 7. Default browser changed in mimeapps.list after approval -> rejects launch.
        const QJsonObject urlArgs{{QStringLiteral("url"), QStringLiteral("https://example.com")}};
        const auto approvedDefault = AppFocus::resolve(policy, urlArgs);
        QVERIFY(!approvedDefault.contains(QStringLiteral("error")));
        QVERIFY(setDefaultBrowser(QStringLiteral("org.example.BrowserB.desktop")));
        QVERIFY(AppFocus::launch(policy, approvedDefault, urlArgs).contains(QStringLiteral("error")));

        // 8. Gio spawn failure (nonexistent Path working directory) returns clean error without ok:true.
        const QJsonObject brokenArgs{{QStringLiteral("app"), QStringLiteral("org.example.BrokenPath.desktop")}};
        const auto approvedBroken = AppFocus::resolve(policy, brokenArgs);
        QVERIFY(!approvedBroken.contains(QStringLiteral("error")));
        const auto brokenReply = AppFocus::launch(policy, approvedBroken, brokenArgs);
        QVERIFY(brokenReply.contains(QStringLiteral("error")));
        QVERIFY(!brokenReply.contains(QStringLiteral("ok")));

        QVERIFY(!fifo.hasPendingData());
    }
};

int main(int argc, char **argv) {
    const auto exeName = QFileInfo(QString::fromLocal8Bit(argv[0])).fileName();
    if (exeName.startsWith(QStringLiteral("fake-"))) {
        if (argc >= 2 && QByteArray(argv[1]) == "--hold") {
            char buf[64];
            for (ssize_t n; (n = ::read(STDIN_FILENO, buf, sizeof(buf))) > 0;)
                if (::write(STDOUT_FILENO, buf, size_t(n)) != n)
                    return 1;
            return 0;
        }
        const auto fifoPath = qgetenv(kRecordFifoEnv);
        if (!fifoPath.isEmpty()) {
            QJsonArray args;
            for (int i = 0; i < argc; ++i)
                args.append(QString::fromLocal8Bit(argv[i]));
            QJsonObject payload{{QStringLiteral("argv"), args}};
            if (qEnvironmentVariableIsSet("TEST_TAG"))
                payload.insert(QStringLiteral("tag"), QString::fromLocal8Bit(qgetenv("TEST_TAG")));
            const auto line = QJsonDocument(payload).toJson(QJsonDocument::Compact) + '\n';
            const int fd = ::open(fifoPath.constData(), O_WRONLY);
            if (fd >= 0) {
                const auto written = ::write(fd, line.constData(), static_cast<size_t>(line.size()));
                Q_UNUSED(written);
                ::close(fd);
            }
        }
        return 0;
    }

    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QUICK_BACKEND", "software");
    QTemporaryDir home;
    if (!home.isValid())
        return 1;
    const auto root = home.path();
    qputenv("HOME", root.toUtf8());
    qputenv("XDG_DATA_HOME", (root + QStringLiteral("/share")).toUtf8());
    qputenv("XDG_DATA_DIRS", (root + QStringLiteral("/share")).toUtf8());
    qputenv("XDG_CONFIG_HOME", (root + QStringLiteral("/config")).toUtf8());
    qputenv("XDG_CONFIG_DIRS", (root + QStringLiteral("/config")).toUtf8());
    qputenv("XDG_CACHE_HOME", (root + QStringLiteral("/cache")).toUtf8());
    qputenv("XDG_RUNTIME_DIR", (root + QStringLiteral("/run")).toUtf8());
    QDir().mkpath(root + QStringLiteral("/run"));
    qputenv("PATH", (root + QStringLiteral("/hyprbin:") + root + QStringLiteral("/bin")).toUtf8());
    qputenv("HYPRLAND_INSTANCE_SIGNATURE", "isolated-appfocus-test");
    qunsetenv("WAYLAND_DISPLAY");
    qunsetenv("QT_QPA_PLATFORMTHEME");
    qunsetenv("DBUS_SESSION_BUS_ADDRESS");
    qputenv("GIO_USE_VFS", "local");

    QCoreApplication app(argc, argv);
    AppFocusTest tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "appfocus_test.moc"
