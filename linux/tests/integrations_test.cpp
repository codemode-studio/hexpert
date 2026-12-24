#include "integrations.h"
#include "actions.h"
#include "desktop.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>

namespace {
QString gBaseDir;
QString gHomeDir;
QString gBinDir;
QString gXdgDataDir;
QString gXdgConfigDir;
QString gLaunchLog;

bool writeFile(const QString &path, const QByteArray &data, mode_t mode = 0644) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    if (f.write(data) != data.size())
        return false;
    f.close();
    return ::chmod(QFile::encodeName(path).constData(), mode) == 0;
}

void setMtime(const QString &path, time_t sec) {
    struct utimbuf times{sec, sec};
    ::utime(QFile::encodeName(path).constData(), &times);
}

QJsonObject allEnabled() {
    return {{"finder", true}, {"spotlight", true}, {"contacts", true},
            {"mail", true}, {"messages", true}, {"shortcuts", true}};
}

QString waitForLaunchLog(const QString &expectedMarker) {
    QFileSystemWatcher watcher({gBaseDir});
    QSignalSpy spy(&watcher, &QFileSystemWatcher::directoryChanged);
    for (int i = 0; i < 40; ++i) {
        QFile f(gLaunchLog);
        if (f.open(QIODevice::ReadOnly)) {
            const auto content = QString::fromUtf8(f.readAll());
            if (content.contains(expectedMarker))
                return content;
        }
        spy.wait(50);
    }
    QFile f(gLaunchLog);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString{};
}

void clearLaunchLog() {
    QFile::remove(gLaunchLog);
}

bool installFixtureHandlers() {
    const auto recorder = gBinDir + "/record-launch";
    const QByteArray script = "#!/bin/sh\n"
        "printf '%s\\n' \"$*\" >> \"" + gLaunchLog.toUtf8() + "\"\n";
    if (!writeFile(recorder, script, 0755))
        return false;

    auto writeDesktop = [&](const QString &dir, const QString &file, const QString &name,
                            const QString &execArgs, const QString &mime, const QString &extra = {}) {
        const QString content = "[Desktop Entry]\nType=Application\nName=" + name + "\n"
            + "Exec=" + recorder + " " + execArgs + "\n"
            + (mime.isEmpty() ? QString{} : ("MimeType=" + mime + "\n"))
            + extra;
        return writeFile(dir + '/' + file, content.toUtf8(), 0644);
    };

    const auto appsDir = gXdgDataDir + "/applications";
    if (!writeDesktop(appsDir, "fixture-browser.desktop", "Fixture Browser", "browser %u",
                      "x-scheme-handler/http;x-scheme-handler/https;"))
        return false;
    if (!writeDesktop(appsDir, "fixture-editor.desktop", "Fixture Editor", "editor %f", "text/plain;"))
        return false;
    if (!writeDesktop(appsDir, "fixture-files.desktop", "Fixture Files", "files %f", "inode/directory;"))
        return false;
    if (!writeDesktop(appsDir, "fixture-mail.desktop", "Fixture Mail", "mail %u", "x-scheme-handler/mailto;"))
        return false;
    if (!writeDesktop(appsDir, "fixture-sms.desktop", "Fixture SMS", "sms %u", "x-scheme-handler/sms;"))
        return false;
    if (!writeDesktop(appsDir, "fixture-xmpp.desktop", "Fixture XMPP", "xmpp %u", "x-scheme-handler/xmpp;"))
        return false;
    if (!writeDesktop(appsDir, "bitwarden.desktop", "Bitwarden", "bitwarden %f", "text/plain;"))
        return false;
    if (!writeDesktop(appsDir, "hidden-app.desktop", "Hidden App", "hidden %f", "text/plain;", "NoDisplay=true\n"))
        return false;
    if (!writeFile(appsDir + "/evil-shell.desktop",
                   "[Desktop Entry]\nType=Application\nName=Evil Shell\nExec=/bin/sh -c 'echo pwned' %f\nMimeType=text/plain;\n",
                   0644))
        return false;

    const QByteArray mimeapps =
        "[Default Applications]\n"
        "x-scheme-handler/http=fixture-browser.desktop\n"
        "x-scheme-handler/https=fixture-browser.desktop\n"
        "text/plain=fixture-editor.desktop\n"
        "inode/directory=fixture-files.desktop\n"
        "x-scheme-handler/mailto=fixture-mail.desktop\n"
        "x-scheme-handler/sms=fixture-sms.desktop\n"
        "x-scheme-handler/xmpp=fixture-xmpp.desktop\n";
    return writeFile(gXdgConfigDir + "/mimeapps.list", mimeapps, 0644);
}
}

class IntegrationsTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QVERIFY(QDir::homePath().startsWith(gBaseDir));
        QVERIFY(qEnvironmentVariableIsEmpty("DBUS_SESSION_BUS_ADDRESS"));
        QVERIFY(QDir().mkpath(gHomeDir + "/Documents"));
        QVERIFY(QDir().mkpath(gHomeDir + "/Downloads"));
    }

    void integrationKeysAndInitialAvailability() {
        QCOMPARE(Integrations::integration("find_files"), QString("spotlight"));
        for (const auto &tool : {"list_folder", "open", "create_folder", "move_files", "copy_files", "zip_files", "trash_files"})
            QCOMPARE(Integrations::integration(tool), QString("finder"));
        QCOMPARE(Integrations::integration("find_contact"), QString("contacts"));
        QCOMPARE(Integrations::integration("draft_email"), QString("mail"));
        QCOMPARE(Integrations::integration("draft_message"), QString("messages"));
        QCOMPARE(Integrations::integration("send_message"), QString("messages"));
        QCOMPARE(Integrations::integration("list_shortcuts"), QString("shortcuts"));
        QCOMPARE(Integrations::integration("run_shortcut"), QString("shortcuts"));
        QCOMPARE(Integrations::integration("nonexistent"), QString());

        QVERIFY(Integrations::tools({}).isEmpty());

        // Before installing archiver, contacts, handlers, or shortcuts, only baseline tools appear.
        const auto available = Integrations::tools(allEnabled());
        QVERIFY(available.contains("find_files"));
        QVERIFY(available.contains("list_folder"));
        QVERIFY(available.contains("open"));
        QVERIFY(available.contains("create_folder"));
        QVERIFY(available.contains("move_files"));
        QVERIFY(available.contains("copy_files"));
        QVERIFY(available.contains("trash_files"));
        QVERIFY(!available.contains("zip_files"));
        QVERIFY(!available.contains("find_contact"));
        QVERIFY(!available.contains("draft_email"));
        QVERIFY(!available.contains("draft_message"));
        QVERIFY(!available.contains("send_message"));
        QVERIFY(!available.contains("list_shortcuts"));
        QVERIFY(!available.contains("run_shortcut"));

        for (auto it = available.constBegin(); it != available.constEnd(); ++it) {
            const auto def = it.value().toObject();
            QCOMPARE(def["name"].toString(), it.key());
            QVERIFY(!def["description"].toString().isEmpty());
            const auto schema = def["inputSchema"].toObject();
            QCOMPARE(schema["type"].toString(), QString("object"));
            QVERIFY(schema["properties"].isObject());
            QVERIFY(schema["required"].isArray());
            QCOMPARE(schema["additionalProperties"].toBool(true), false);
        }

        // Disabling finder hides finder tools while keeping spotlight.
        const auto onlySpotlight = Integrations::tools({{"spotlight", true}, {"finder", false}});
        QCOMPARE(onlySpotlight.keys(), QStringList{"find_files"});

        // status() matches real tool availability independent of user toggles.
        const auto st = Integrations::status();
        const QStringList keys{"finder", "spotlight", "contacts", "mail", "messages", "shortcuts"};
        QCOMPARE(st.keys().size(), keys.size());
        for (const auto &k : keys) {
            QVERIFY2(st.contains(k), qPrintable(k));
            const bool avail = st[k].toObject()["available"].toBool();
            const bool hasTools = !Integrations::tools({{k, true}}).isEmpty();
            QCOMPARE(avail, hasTools);
        }
        QCOMPARE(st["finder"].toObject()["available"].toBool(), true);
        QCOMPARE(st["finder"].toObject()["archiver"].toBool(), false);
        QCOMPARE(st["finder"].toObject()["fileManager"].toBool(), false);
        QCOMPARE(st["finder"].toObject()["code"].toString(), QString("missing_optional"));
        QCOMPARE(st["spotlight"].toObject()["available"].toBool(), true);
        QCOMPARE(st["spotlight"].toObject()["code"].toString(), QString("ready"));
        QCOMPARE(st["contacts"].toObject()["available"].toBool(), false);
        QCOMPARE(st["contacts"].toObject()["code"].toString(), QString("contacts_dir_missing"));
        QCOMPARE(st["mail"].toObject()["available"].toBool(), false);
        QCOMPARE(st["mail"].toObject()["code"].toString(), QString("mail_no_handler"));
        QCOMPARE(st["messages"].toObject()["available"].toBool(), false);
        QCOMPARE(st["messages"].toObject()["code"].toString(), QString("messages_no_handler"));
        QCOMPARE(st["shortcuts"].toObject()["available"].toBool(), false);
        QCOMPARE(st["shortcuts"].toObject()["code"].toString(), QString("shortcuts_dir_missing"));

        // Initial read-only test() results before configuring optional integrations.
        QCOMPARE(Integrations::test("finder")["ok"].toBool(), true);
        QCOMPARE(Integrations::test("spotlight")["ok"].toBool(), true);
        QCOMPARE(Integrations::test("contacts")["code"].toString(), QString("contacts_dir_missing"));
        QCOMPARE(Integrations::test("mail")["code"].toString(), QString("mail_no_handler"));
        QCOMPARE(Integrations::test("messages")["code"].toString(), QString("messages_no_handler"));
        QCOMPARE(Integrations::test("shortcuts")["code"].toString(), QString("shortcuts_dir_missing"));
        QCOMPARE(Integrations::test("nonexistent")["code"].toString(), QString("unknown_integration"));
    }

    void argumentValidationAndUnsupportedTools() {
        QVERIFY(Integrations::perform("unknown_tool", {}).contains("error"));
        QVERIFY(Integrations::perform("send_message", {{"to", "+15551234567"}, {"text", "hi"}}).contains("error"));
        QVERIFY(Integrations::perform("list_folder", {}).contains("error"));
        QVERIFY(Integrations::perform("list_folder", {{"path", "~/Documents"}, {"extra", true}}).contains("error"));
        QVERIFY(Integrations::perform("find_files", {{"query", "a"}, {"limit", 0}}).contains("error"));
        QVERIFY(Integrations::perform("find_files", {{"query", "a"}, {"limit", 1.5}}).contains("error"));
        QVERIFY(Integrations::perform("find_files", {{"query", "a"}, {"names_only", "yes"}}).contains("error"));
        QVERIFY(Integrations::perform("trash_files", {{"paths", QJsonArray{}}}).contains("error"));
        QVERIFY(Integrations::perform("trash_files", {{"paths", QJsonArray{123}}}).contains("error"));
    }

    void pathSecurityGuards() {
        const auto outsideFile = gBaseDir + "/outside.txt";
        QVERIFY(writeFile(outsideFile, "outside secret"));
        QVERIFY(writeFile(gHomeDir + "/.bashrc", "export SECRET=1"));
        QVERIFY(writeFile(gHomeDir + "/.ssh/id_rsa", "private key"));
        QVERIFY(writeFile(gHomeDir + "/.config/hexpert/config.json", "{}"));
        QVERIFY(writeFile(gHomeDir + "/Documents/.env", "API_KEY=secret"));
        QVERIFY(writeFile(gHomeDir + "/Documents/server.pem", "CERT"));
        QVERIFY(writeFile(gHomeDir + "/Documents/secrets.json", "{}"));
        QVERIFY(writeFile(gHomeDir + "/keyrings/login.keyring", "keyring"));

        const auto escapeLink = gHomeDir + "/Documents/escape-link";
        QCOMPARE(::symlink(QFile::encodeName(outsideFile).constData(), QFile::encodeName(escapeLink).constData()), 0);
        const auto danglingLink = gHomeDir + "/Documents/dangling-link";
        QCOMPARE(::symlink("/nonexistent/target", QFile::encodeName(danglingLink).constData()), 0);

        const QStringList forbidden{
            "relative/path.txt",
            "/etc/passwd",
            outsideFile,
            "~/Documents/../.ssh/id_rsa",
            "~/.bashrc",
            "~/.ssh/id_rsa",
            "~/.config/hexpert/config.json",
            "~/Documents/.env",
            "~/Documents/server.pem",
            "~/Documents/secrets.json",
            "~/keyrings/login.keyring",
            escapeLink,
            danglingLink,
            gXdgConfigDir + "/hexpert",
            gXdgDataDir + "/hexpert"
        };
        for (const auto &bad : forbidden) {
            QVERIFY2(Integrations::perform("open", {{"target", bad}}).contains("error"), qPrintable(bad));
            QVERIFY2(Integrations::perform("trash_files", {{"paths", QJsonArray{bad}}}).contains("error"), qPrintable(bad));
            QVERIFY2(Integrations::perform("copy_files", {{"paths", QJsonArray{bad}}, {"destination", "~/Downloads"}}).contains("error"), qPrintable(bad));
            QVERIFY2(Integrations::perform("move_files", {{"paths", QJsonArray{bad}}, {"destination", "~/Downloads"}}).contains("error"), qPrintable(bad));
        }

        // Cannot mutate or reveal home root itself.
        QVERIFY(Integrations::perform("create_folder", {{"path", "~"}}).contains("error"));
        QVERIFY(Integrations::perform("trash_files", {{"paths", QJsonArray{"~"}}}).contains("error"));
        QVERIFY(Integrations::perform("move_files", {{"paths", QJsonArray{"~"}}, {"destination", "~/Downloads"}}).contains("error"));
        QVERIFY(Integrations::perform("copy_files", {{"paths", QJsonArray{"~"}}, {"destination", "~/Downloads"}}).contains("error"));
        QVERIFY(Integrations::perform("open", {{"target", "~"}, {"reveal", true}}).contains("error"));

        // Verify forbidden files still exist untouched.
        QVERIFY(QFile::exists(outsideFile));
        QVERIFY(QFile::exists(gHomeDir + "/.ssh/id_rsa"));
        QVERIFY(QFile::exists(gHomeDir + "/Documents/.env"));
    }

    void findFilesAndListFolder() {
        const auto older = gHomeDir + "/Documents/alpha.txt";
        const auto newer = gHomeDir + "/Documents/Relatório-2026.txt";
        const auto nested = gHomeDir + "/Documents/Notes/invoice-march.md";
        const auto binary = gHomeDir + "/Documents/binary.dat";
        QVERIFY(writeFile(older, "Quarterly budget summary\n"));
        QVERIFY(writeFile(newer, "Plain notes without keyword\n"));
        QVERIFY(writeFile(nested, "Invoice total for Acme Corp\n"));
        QVERIFY(writeFile(binary, QByteArray("invoice\0binary\0data", 19)));
        setMtime(older, 1700000100);
        setMtime(newer, 1700000200);
        setMtime(nested, 1700000300);

        // list_folder: newest first, excludes dotfiles, symlinks, and sensitive files.
        const auto listed = Integrations::perform("list_folder", {{"path", "~/Documents"}});
        QVERIFY(!listed.contains("error"));
        const auto entries = listed["entries"].toArray();
        QStringList listedNames;
        for (const QJsonValue v : entries)
            listedNames.append(QFileInfo(v["path"].toString()).fileName());
        QVERIFY(listedNames.contains("Relatório-2026.txt"));
        QVERIFY(listedNames.contains("alpha.txt"));
        QVERIFY(listedNames.contains("Notes"));
        QVERIFY(!listedNames.contains(".env"));
        QVERIFY(!listedNames.contains("server.pem"));
        QVERIFY(!listedNames.contains("secrets.json"));
        QVERIFY(!listedNames.contains("escape-link"));
        QVERIFY(!listedNames.contains("dangling-link"));
        QVERIFY(listedNames.indexOf("Relatório-2026.txt") < listedNames.indexOf("alpha.txt"));

        // find_files by name (case and diacritic insensitive).
        const auto byName = Integrations::perform("find_files", {{"query", "relatorio"}, {"names_only", true}});
        QVERIFY(!byName.contains("error"));
        QCOMPARE(byName["files"].toArray().size(), 1);
        QCOMPARE(byName["files"].toArray().first()["path"].toString(), newer);

        // find_files by content skips binary files and dotfiles.
        const auto byContent = Integrations::perform("find_files", {{"query", "acme invoice"}, {"folder", "~/Documents"}});
        QVERIFY(!byContent.contains("error"));
        QCOMPARE(byContent["files"].toArray().size(), 1);
        QCOMPARE(byContent["files"].toArray().first()["path"].toString(), nested);

        // Secret inside .env must never appear in content search.
        const auto noSecret = Integrations::perform("find_files", {{"query", "API_KEY"}});
        QVERIFY(!noSecret.contains("error"));
        QVERIFY(noSecret["files"].toArray().isEmpty());
        QVERIFY(noSecret["text"].toString().contains("No files found"));

        // Binary file containing "invoice" must not match content search.
        const auto noBinary = Integrations::perform("find_files", {{"query", "binary"}, {"names_only", false}});
        for (const QJsonValue v : noBinary["files"].toArray())
            QVERIFY(v["path"].toString() == binary); // matches filename only, check non-matching filename:
        const auto hiddenBin = gHomeDir + "/Documents/blob.dat";
        QVERIFY(writeFile(hiddenBin, QByteArray("unique_bin_token\0payload", 24)));
        const auto binContent = Integrations::perform("find_files", {{"query", "unique_bin_token"}});
        QVERIFY(binContent["files"].toArray().isEmpty());
    }

    void createMoveAndCopyFiles() {
        const auto created = Integrations::perform("create_folder", {{"path", "~/Work/Projects/Q4"}});
        QVERIFY(!created.contains("error"));
        QCOMPARE(created["ok"].toBool(), true);
        QVERIFY(QFileInfo(gHomeDir + "/Work/Projects/Q4").isDir());
        // Idempotent when directory already exists.
        QVERIFY(!Integrations::perform("create_folder", {{"path", "~/Work/Projects/Q4"}}).contains("error"));

        const auto srcA = gHomeDir + "/Work/a.txt";
        const auto srcB = gHomeDir + "/Work/b.txt";
        QVERIFY(writeFile(srcA, "hello A"));
        QVERIFY(writeFile(srcB, "hello B"));
        // Refuses create_folder over existing file.
        QVERIFY(Integrations::perform("create_folder", {{"path", "~/Work/a.txt"}}).contains("error"));

        // Copy files into new folder.
        const auto copied = Integrations::perform("copy_files", {
            {"paths", QJsonArray{"~/Work/a.txt", "~/Work/b.txt"}},
            {"destination", "~/Work/Copied"}
        });
        QVERIFY(!copied.contains("error"));
        QVERIFY(QFile::exists(gHomeDir + "/Work/Copied/a.txt"));
        QVERIFY(QFile::exists(gHomeDir + "/Work/Copied/b.txt"));
        QVERIFY(QFile::exists(srcA));

        // Never overwrites existing target.
        QVERIFY(writeFile(srcA, "modified A"));
        const auto overwriteCopy = Integrations::perform("copy_files", {
            {"paths", QJsonArray{"~/Work/a.txt"}},
            {"destination", "~/Work/Copied"}
        });
        QVERIFY(overwriteCopy.contains("error"));
        QFile origCopy(gHomeDir + "/Work/Copied/a.txt");
        QVERIFY(origCopy.open(QIODevice::ReadOnly));
        QCOMPARE(origCopy.readAll(), QByteArray("hello A"));

        // Refuses copying folder containing symlink or dotfile.
        QVERIFY(QDir().mkpath(gHomeDir + "/Work/DirtyDir"));
        QVERIFY(writeFile(gHomeDir + "/Work/DirtyDir/ok.txt", "ok"));
        QCOMPARE(::symlink("/etc/hosts", QFile::encodeName(gHomeDir + "/Work/DirtyDir/link").constData()), 0);
        QVERIFY(Integrations::perform("copy_files", {
            {"paths", QJsonArray{"~/Work/DirtyDir"}},
            {"destination", "~/Work/CleanDest"}
        }).contains("error"));
        QVERIFY(!QFile::exists(gHomeDir + "/Work/CleanDest/DirtyDir"));

        // Refuses moving folder into itself.
        QVERIFY(Integrations::perform("move_files", {
            {"paths", QJsonArray{"~/Work/Projects"}},
            {"destination", "~/Work/Projects/Q4/Sub"}
        }).contains("error"));

        // Move files with overwrite refusal checks atomicity of batch.
        const auto badMove = Integrations::perform("move_files", {
            {"paths", QJsonArray{"~/Work/b.txt", "~/Work/a.txt"}},
            {"destination", "~/Work/Copied"}
        });
        QVERIFY(badMove.contains("error"));
        QVERIFY(QFile::exists(srcB)); // nothing moved when batch failed

        const auto moved = Integrations::perform("move_files", {
            {"paths", QJsonArray{"~/Work/a.txt", "~/Work/b.txt"}},
            {"destination", "~/Work/Moved"}
        });
        QVERIFY(!moved.contains("error"));
        QVERIFY(!QFile::exists(srcA));
        QVERIFY(!QFile::exists(srcB));
        QVERIFY(QFile::exists(gHomeDir + "/Work/Moved/a.txt"));
        QVERIFY(QFile::exists(gHomeDir + "/Work/Moved/b.txt"));
    }

    void zipFiles() {
        // Without archiver in isolated PATH, zip_files is unavailable.
        QVERIFY(!Integrations::tools(allEnabled()).contains("zip_files"));
        QVERIFY(Integrations::perform("zip_files", {
            {"paths", QJsonArray{"~/Work/Moved/a.txt"}},
            {"destination", "~/Work/out.zip"}
        }).contains("error"));

        // Expose bsdtar inside isolated bin dir.
        const QString systemBsdtar = QFile::exists("/usr/bin/bsdtar") ? "/usr/bin/bsdtar" : "/bin/bsdtar";
        QVERIFY(QFile::exists(systemBsdtar));
        const auto binBsdtar = gBinDir + "/bsdtar";
        QCOMPARE(::symlink(QFile::encodeName(systemBsdtar).constData(), QFile::encodeName(binBsdtar).constData()), 0);

        QVERIFY(Integrations::tools(allEnabled()).contains("zip_files"));

        const auto zipped = Integrations::perform("zip_files", {
            {"paths", QJsonArray{"~/Work/Moved/a.txt", "~/Work/Moved/b.txt"}},
            {"destination", "~/Work/Archives/bundle.zip"}
        });
        QVERIFY2(!zipped.contains("error"), qPrintable(zipped["error"].toString()));
        const auto zipPath = gHomeDir + "/Work/Archives/bundle.zip";
        QVERIFY(QFileInfo(zipPath).isFile());

        // Verify ZIP contents with bsdtar -tf.
        QProcess listProc;
        listProc.start(binBsdtar, {"-tf", zipPath});
        QVERIFY(listProc.waitForFinished(5000));
        QCOMPARE(listProc.exitCode(), 0);
        const auto listing = QString::fromUtf8(listProc.readAllStandardOutput());
        QVERIFY(listing.contains("bundle/a.txt"));
        QVERIFY(listing.contains("bundle/b.txt"));

        // Refuses overwriting existing zip, non-.zip extension, and dirty folder with symlink.
        QVERIFY(Integrations::perform("zip_files", {
            {"paths", QJsonArray{"~/Work/Moved/a.txt"}},
            {"destination", "~/Work/Archives/bundle.zip"}
        }).contains("error"));
        QVERIFY(Integrations::perform("zip_files", {
            {"paths", QJsonArray{"~/Work/Moved/a.txt"}},
            {"destination", "~/Work/Archives/bundle.tar"}
        }).contains("error"));
        QVERIFY(Integrations::perform("zip_files", {
            {"paths", QJsonArray{"~/Work/DirtyDir"}},
            {"destination", "~/Work/Archives/dirty.zip"}
        }).contains("error"));

        QFile::remove(binBsdtar);
    }

    void trashFiles() {
        const auto target = gHomeDir + "/Downloads/disposable.txt";
        QVERIFY(writeFile(target, "trash me safely"));

        const auto res = Integrations::perform("trash_files", {{"paths", QJsonArray{"~/Downloads/disposable.txt"}}});
        QVERIFY2(!res.contains("error"), qPrintable(res["error"].toString()));
        QCOMPARE(res["ok"].toBool(), true);
        QVERIFY(!QFile::exists(target));
        // Reversible: landed inside isolated XDG_DATA_HOME/Trash, not permanently deleted.
        QVERIFY(QFile::exists(gXdgDataDir + "/Trash/files/disposable.txt"));
        QVERIFY(QFile::exists(gXdgDataDir + "/Trash/info/disposable.txt.trashinfo"));
    }

    void contactsAndRecipientResolution() {
        QVERIFY(!Integrations::tools(allEnabled()).contains("find_contact"));
        QVERIFY(Integrations::perform("find_contact", {{"name", "Ana"}}).contains("error"));

        const auto contactsDir = gXdgDataDir + "/hexpert/contacts";
        QVERIFY(QDir().mkpath(contactsDir));
        const QByteArray vcf =
            "\xEF\xBB\xBF"
            "BEGIN:VCARD\r\n"
            "VERSION:3.0\r\n"
            "FN:Ana Lima\r\n"
            "ORG:Acme;Design\r\n"
            "TEL;TYPE=CELL:+55 11 99999-0000\r\n"
            "EMAIL;TYPE=WORK:ana@example.com\r\n"
            "END:VCARD\r\n"
            "BEGIN:VCARD\r\n"
            "VERSION:4.0\r\n"
            "N:Silva;Jos=C3=A9;;;\r\n"
            "FN;CHARSET=UTF-8;ENCODING=QUOTED-PRINTABLE:Jos=C3=A9\r\n"
            "  Silva\r\n"
            "TEL;VALUE=uri:tel:+1 (555) 123-4567\r\n"
            "TEL;TYPE=WORK:+1 (555) 987-6543\r\n"
            "EMAIL:mailto:jose@example.org\r\n"
            "END:VCARD\r\n"
            "BEGIN:VCARD\r\n"
            "VERSION:3.0\r\n"
            "FN:Mia Chen\r\n"
            "EMAIL:mia@example.net\r\n"
            "END:VCARD\r\n";
        QVERIFY(writeFile(contactsDir + "/friends.vcf", vcf, 0600));
        // Dotfile and symlink inside contacts dir must be ignored.
        QVERIFY(writeFile(contactsDir + "/.hidden.vcf", "BEGIN:VCARD\nFN:Hidden Person\nEMAIL:h@example.com\nEND:VCARD\n", 0600));
        QCOMPARE(::symlink(QFile::encodeName(gBaseDir + "/outside.txt").constData(),
                           QFile::encodeName(contactsDir + "/symlink.vcf").constData()), 0);

        QVERIFY(Integrations::tools(allEnabled()).contains("find_contact"));

        const auto ana = Integrations::perform("find_contact", {{"name", "Ana"}});
        QVERIFY(!ana.contains("error"));
        QCOMPARE(ana["contacts"].toArray().size(), 1);
        const auto anaObj = ana["contacts"].toArray().first().toObject();
        QCOMPARE(anaObj["name"].toString(), QString("Ana Lima"));
        QCOMPARE(anaObj["organization"].toString(), QString("Acme Design"));
        QCOMPARE(anaObj["phones"].toArray().first().toString(), QString("+55 11 99999-0000"));
        QCOMPARE(anaObj["emails"].toArray().first().toString(), QString("ana@example.com"));

        // Diacritic-insensitive lookup + quoted-printable unfolding.
        const auto jose = Integrations::perform("find_contact", {{"name", "jose"}});
        QCOMPARE(jose["contacts"].toArray().size(), 1);
        QCOMPARE(jose["contacts"].toArray().first()["name"].toString(), QString("José Silva"));
        QCOMPARE(jose["contacts"].toArray().first()["phones"].toArray().size(), 2);

        // Hidden .vcf was ignored.
        const auto hidden = Integrations::perform("find_contact", {{"name", "Hidden"}});
        QVERIFY(hidden["contacts"].toArray().isEmpty());

        // LocalIntegration-equivalent address & recipient disambiguation.
        QVERIFY(Integrations::isAddress("ana@example.com"));
        QVERIFY(Integrations::isAddress("+55 11 99999-0000"));
        QVERIFY(!Integrations::isAddress("Ana"));

        const auto resolvedAna = Integrations::resolveRecipient("Ana", ana["contacts"].toArray());
        QCOMPARE(resolvedAna["address"].toString(), QString("+55 11 99999-0000"));

        const auto mia = Integrations::perform("find_contact", {{"name", "Mia"}});
        const auto resolvedMia = Integrations::resolveRecipient("Mia", mia["contacts"].toArray());
        QCOMPARE(resolvedMia["address"].toString(), QString("mia@example.net"));

        // Multiple phone numbers on José -> ambiguous.
        QVERIFY(Integrations::resolveRecipient("José", jose["contacts"].toArray()).contains("error"));
        // Multiple contacts -> ambiguous.
        QJsonArray both;
        both.append(anaObj);
        both.append(mia["contacts"].toArray().first());
        QVERIFY(Integrations::resolveRecipient("Ana", both).contains("error"));
    }

    void handlersOpenDraftsAndShortcuts() {
        QVERIFY(installFixtureHandlers());
        // GLib refreshes desktop/mimeapps directories asynchronously via its worker inotify monitor.
        QVERIFY(QTest::qWaitFor([] { return Integrations::status()["mail"].toObject()["available"].toBool(); }, 2000));

        // Set up user-defined desktop shortcuts in isolated XDG_CONFIG_HOME/hexpert/shortcuts.
        const auto shortcutsDir = gXdgConfigDir + "/hexpert/shortcuts";
        QVERIFY(QDir().mkpath(shortcutsDir));
        const auto recorder = gBinDir + "/record-launch";
        QVERIFY(writeFile(shortcutsDir + "/focus-mode.desktop",
            ("[Desktop Entry]\nType=Application\nName=Focus Mode\nExec=" + recorder + " shortcut-focus\n").toUtf8(), 0644));
        // Unsafe / invalid shortcuts that must be ignored:
        QVERIFY(writeFile(shortcutsDir + "/shell-evil.desktop",
            "[Desktop Entry]\nType=Application\nName=Shell Evil\nExec=/bin/sh -c 'echo pwned'\n", 0644));
        QVERIFY(writeFile(shortcutsDir + "/terminal-evil.desktop",
            ("[Desktop Entry]\nType=Application\nName=Terminal Evil\nTerminal=true\nExec=" + recorder + " term\n").toUtf8(), 0644));
        QVERIFY(writeFile(shortcutsDir + "/protected.desktop",
            ("[Desktop Entry]\nType=Application\nName=1Password Sync\nExec=" + recorder + " pw\n").toUtf8(), 0644));
        QVERIFY(writeFile(shortcutsDir + "/nodisplay.desktop",
            ("[Desktop Entry]\nType=Application\nName=Hidden Shortcut\nNoDisplay=true\nExec=" + recorder + " hid\n").toUtf8(), 0644));
        QVERIFY(writeFile(shortcutsDir + "/world-writable.desktop",
            ("[Desktop Entry]\nType=Application\nName=World Writable\nExec=" + recorder + " ww\n").toUtf8(), 0666));
        QCOMPARE(::symlink(QFile::encodeName(shortcutsDir + "/focus-mode.desktop").constData(),
                           QFile::encodeName(shortcutsDir + "/symlink-shortcut.desktop").constData()), 0);

        // Availability now exposes draft_email, draft_message, list_shortcuts, run_shortcut.
        const auto available = Integrations::tools(allEnabled());
        QVERIFY(available.contains("draft_email"));
        QVERIFY(available.contains("draft_message"));
        QVERIFY(available.contains("list_shortcuts"));
        QVERIFY(available.contains("run_shortcut"));
        QVERIFY(!available.contains("send_message"));

        // open safe text file in default handler.
        const auto doc = gHomeDir + "/Documents/readme.txt";
        QVERIFY(writeFile(doc, "hello world"));
        clearLaunchLog();
        const auto openDoc = Integrations::perform("open", {{"target", "~/Documents/readme.txt"}});
        QVERIFY2(!openDoc.contains("error"), qPrintable(openDoc["error"].toString()));
        QVERIFY(waitForLaunchLog("editor " + doc).contains("editor " + doc));

        // open with named app, refusing protected and hidden apps.
        clearLaunchLog();
        QVERIFY(!Integrations::perform("open", {{"target", "~/Documents/readme.txt"}, {"app", "Fixture Editor"}}).contains("error"));
        QVERIFY(waitForLaunchLog("editor " + doc).contains("editor " + doc));
        QVERIFY(Integrations::perform("open", {{"target", "~/Documents/readme.txt"}, {"app", "Bitwarden"}}).contains("error"));
        QVERIFY(Integrations::perform("open", {{"target", "~/Documents/readme.txt"}, {"app", "Hidden App"}}).contains("error"));
        QVERIFY(Integrations::perform("open", {{"target", "~/Documents/readme.txt"}, {"app", "Evil Shell"}}).contains("error"));

        // reveal falls back to default inode/directory handler on parent folder (no live D-Bus).
        clearLaunchLog();
        const auto revealed = Integrations::perform("open", {{"target", "~/Documents/readme.txt"}, {"reveal", true}});
        QVERIFY2(!revealed.contains("error"), qPrintable(revealed["error"].toString()));
        QVERIFY(waitForLaunchLog("files " + gHomeDir + "/Documents").contains("files " + gHomeDir + "/Documents"));
        QVERIFY(Integrations::perform("open", {{"target", "~/Documents/readme.txt"}, {"reveal", true}, {"app", "Fixture Files"}}).contains("error"));

        // open blocks executable scripts, binaries, and .desktop launchers (even 0644).
        const auto scriptFile = gHomeDir + "/Documents/run.sh";
        QVERIFY(writeFile(scriptFile, "#!/bin/sh\necho hi\n", 0755));
        QVERIFY(Integrations::perform("open", {{"target", "~/Documents/run.sh"}}).contains("error"));
        const auto desktopFile = gHomeDir + "/Documents/evil.desktop";
        QVERIFY(writeFile(desktopFile, "[Desktop Entry]\nType=Application\nName=Evil\nExec=/bin/sh -c id\n", 0644));
        QVERIFY(Integrations::perform("open", {{"target", "~/Documents/evil.desktop"}}).contains("error"));
        const auto execBin = gHomeDir + "/Documents/tool";
        QVERIFY(writeFile(execBin, "bin", 0755));
        QVERIFY(Integrations::perform("open", {{"target", "~/Documents/tool"}}).contains("error"));

        // open http/https URLs and block dangerous URI schemes.
        clearLaunchLog();
        const auto openUrl = Integrations::perform("open", {{"target", "https://example.com/path?a=1"}});
        QVERIFY2(!openUrl.contains("error"), qPrintable(openUrl["error"].toString()));
        QVERIFY(waitForLaunchLog("browser https://example.com/path?a=1").contains("browser https://example.com/path?a=1"));
        for (const auto &badUri : {"file:///etc/passwd", "javascript:alert(1)", "data:text/html,hi", "ssh://user@host", "mailto:a@b.com", "sms:+15551234567"})
            QVERIFY2(Integrations::perform("open", {{"target", badUri}}).contains("error"), badUri);
        QVERIFY(Integrations::perform("open", {{"target", "https://example.com"}, {"reveal", true}}).contains("error"));

        // draft_email launches mailto handler with percent-encoded URI and rejects header injection or attachments without xdg-email.
        clearLaunchLog();
        const auto mailRes = Integrations::perform("draft_email", {
            {"to", QJsonArray{"ana@example.com", "mia@example.net"}},
            {"subject", "Project Update"},
            {"body", "Hello team,\nReady to review."}
        });
        QVERIFY2(!mailRes.contains("error"), qPrintable(mailRes["error"].toString()));
        const auto mailLog = waitForLaunchLog("mail mailto:ana@example.com,mia@example.net");
        QVERIFY(mailLog.contains("subject=Project%20Update"));
        QVERIFY(mailLog.contains("body=Hello%20team%2C%0AReady%20to%20review."));
        QVERIFY(Integrations::perform("draft_email", {
            {"to", QJsonArray{"ana@example.com"}}, {"subject", "Bad\nBcc:evil@x.com"}, {"body", "hi"}
        }).contains("error"));
        QVERIFY(Integrations::perform("draft_email", {
            {"to", QJsonArray{"not-an-email"}}, {"subject", "Hi"}, {"body", "hi"}
        }).contains("error"));
        QVERIFY(Integrations::perform("draft_email", {
            {"to", QJsonArray{"ana@example.com"}}, {"subject", "Hi"}, {"body", "hi"},
            {"attachments", QJsonArray{"~/Documents/readme.txt"}}
        }).contains("error"));

        // draft_message launches SMS handler for phone and XMPP handler for JID.
        clearLaunchLog();
        const auto smsRes = Integrations::perform("draft_message", {
            {"to", "+55 (11) 99999-0000"},
            {"text", "On my way!"}
        });
        QVERIFY2(!smsRes.contains("error"), qPrintable(smsRes["error"].toString()));
        QVERIFY(waitForLaunchLog("sms sms:+5511999990000?body=On%20my%20way%21").contains("sms:+5511999990000?body=On%20my%20way%21"));

        clearLaunchLog();
        const auto xmppRes = Integrations::perform("draft_message", {
            {"to", "ana@example.com"},
            {"text", "See you soon"}
        });
        QVERIFY2(!xmppRes.contains("error"), qPrintable(xmppRes["error"].toString()));
        QVERIFY(waitForLaunchLog("xmpp xmpp:ana@example.com?message;body=See%20you%20soon").contains("xmpp:ana@example.com?message;body=See%20you%20soon"));
        QVERIFY(Integrations::perform("draft_message", {{"to", "Ana"}, {"text", "hi"}}).contains("error"));
        QVERIFY(Integrations::perform("draft_message", {{"to", "+15551234567"}, {"text", "   "}}).contains("error"));

        // list_shortcuts & run_shortcut expose ONLY valid safe shortcuts.
        const auto listed = Integrations::perform("list_shortcuts", {});
        QVERIFY(!listed.contains("error"));
        QCOMPARE(listed["shortcuts"].toArray(), QJsonArray{"Focus Mode"});

        clearLaunchLog();
        QVERIFY(Integrations::perform("run_shortcut", {{"name", "focus mode"}}).contains("error"));
        const auto shortcut = Integrations::inspectShortcut("focus mode");
        const auto ran = Integrations::runShortcut("focus mode", shortcut["digest"].toString());
        QVERIFY2(!ran.contains("error"), qPrintable(ran["error"].toString()));
        QVERIFY(waitForLaunchLog("shortcut-focus").contains("shortcut-focus"));

        QVERIFY(Integrations::inspectShortcut("Shell Evil").contains("error"));
        QVERIFY(Integrations::inspectShortcut("Terminal Evil").contains("error"));
        QVERIFY(Integrations::inspectShortcut("1Password Sync").contains("error"));
        QVERIFY(Integrations::inspectShortcut("Hidden Shortcut").contains("error"));
        QVERIFY(Integrations::inspectShortcut("World Writable").contains("error"));
        QVERIFY(Integrations::inspectShortcut("symlink-shortcut").contains("error"));
        QVERIFY(Integrations::perform("run_shortcut", {{"name", "Focus Mode"}, {"input", "extra"}}).contains("error"));

        // Finder tools cannot reach Hexpert's shortcuts or contacts directories.
        QVERIFY(Integrations::perform("list_folder", {{"path", shortcutsDir}}).contains("error"));
        QVERIFY(Integrations::perform("list_folder", {{"path", gXdgDataDir + "/hexpert/contacts"}}).contains("error"));
    }

    void securityHardeningRegressions() {
        const auto shortcutsDir = gXdgConfigDir + "/hexpert/shortcuts";
        const auto appsDir = gXdgDataDir + "/applications";
        const auto recorder = gBinDir + "/record-launch";

        // Install fake wrapper/interpreter/terminal/flatpak binaries in isolated bin dir (never executed).
        for (const auto *bin : {"nohup", "python3", "kitty", "flatpak"}) {
            QVERIFY(writeFile(gBinDir + '/' + QLatin1String(bin), "#!/bin/sh\nexit 0\n", 0755));
        }

        // Risk 1: Exec bypasses via wrappers, interpreters, terminal emulators, DBusActivatable, and Flatpak protected apps.
        QVERIFY(writeFile(shortcutsDir + "/wrapper-evil.desktop",
            ("[Desktop Entry]\nType=Application\nName=Wrapper Evil\nExec=" + gBinDir + "/nohup /bin/sh -c id\n").toUtf8(), 0644));
        QVERIFY(writeFile(shortcutsDir + "/python-evil.desktop",
            ("[Desktop Entry]\nType=Application\nName=Python Evil\nExec=" + gBinDir + "/python3 -c 'print(1)'\n").toUtf8(), 0644));
        QVERIFY(writeFile(shortcutsDir + "/kitty-evil.desktop",
            ("[Desktop Entry]\nType=Application\nName=Kitty Evil\nExec=" + gBinDir + "/kitty -e /bin/sh\n").toUtf8(), 0644));
        QVERIFY(writeFile(shortcutsDir + "/dbus-evil.desktop",
            ("[Desktop Entry]\nType=Application\nName=DBus Evil\nDBusActivatable=true\nExec=" + recorder + " dbus\n").toUtf8(), 0644));
        QVERIFY(writeFile(appsDir + "/flatpak-bitwarden.desktop",
            ("[Desktop Entry]\nType=Application\nName=Vault Helper\nExec=" + gBinDir + "/flatpak run com.bitwarden.desktop %f\nMimeType=text/plain;\n").toUtf8(), 0644));

        QVERIFY2(Integrations::inspectShortcut("Wrapper Evil").contains("error"),
                 "Risk 1: wrapper executable in shortcut must be rejected");
        QVERIFY2(Integrations::inspectShortcut("Python Evil").contains("error"),
                 "Risk 1: script interpreter executable in shortcut must be rejected");
        QVERIFY2(Integrations::inspectShortcut("Kitty Evil").contains("error"),
                 "Risk 1: terminal emulator in shortcut without Terminal=true must be rejected");
        QVERIFY2(Integrations::inspectShortcut("DBus Evil").contains("error"),
                 "Risk 1: DBusActivatable shortcut must be rejected");
        QVERIFY2(Integrations::perform("open", {{"target", "~/Documents/readme.txt"}, {"app", "Vault Helper"}}).contains("error"),
                 "Risk 1: flatpak wrapper launching protected app must be rejected");

        // Risk 2: Hidden filename stem alias mismatch in run_shortcut.
        QVERIFY(writeFile(shortcutsDir + "/misleading-alias.desktop",
            ("[Desktop Entry]\nType=Application\nName=Real Action Name\nExec=" + recorder + " real-action\n").toUtf8(), 0644));
        QVERIFY2(Integrations::inspectShortcut("misleading-alias").contains("error"),
                 "Risk 2: shortcut filename stem alias must not bypass Name matching");

        // Risk 3: Percent-encoding URI injection in mailto: and xmpp: recipients.
        clearLaunchLog();
        const auto pctMail = Integrations::perform("draft_email", {
            {"to", QJsonArray{"ana%3Fcc%3Devil@example.com"}},
            {"subject", "Hello"},
            {"body", "Body"}
        });
        QVERIFY2(!pctMail.contains("error"), qPrintable(pctMail["error"].toString()));
        const auto pctMailLog = waitForLaunchLog("mail mailto:");
        QVERIFY2(pctMailLog.contains("mailto:ana%253Fcc%253Devil@example.com?"),
                 qPrintable("Risk 3: raw %3F leaked into mailto URI: " + pctMailLog));

        clearLaunchLog();
        const auto pctXmpp = Integrations::perform("draft_message", {
            {"to", "ana%3Fbody%3Dpwned@example.com"},
            {"text", "Hi"}
        });
        QVERIFY2(!pctXmpp.contains("error"), qPrintable(pctXmpp["error"].toString()));
        const auto pctXmppLog = waitForLaunchLog("xmpp xmpp:");
        QVERIFY2(pctXmppLog.contains("xmpp:ana%253Fbody%253Dpwned@example.com?message;body=Hi"),
                 qPrintable("Risk 3: raw %3F leaked into xmpp URI: " + pctXmppLog));

        // Risk 4: open must reject non-executable shebang/desktop content and URLs with embedded credentials.
        QVERIFY(writeFile(gHomeDir + "/Documents/shebang-note", "#!/bin/sh\necho pwned\n", 0644));
        QVERIFY(writeFile(gHomeDir + "/Documents/launcher-note", "[Desktop Entry]\nType=Application\nName=Sneaky\nExec=/bin/true\n", 0644));
        QVERIFY2(Integrations::perform("open", {{"target", "~/Documents/shebang-note"}}).contains("error"),
                 "Risk 4: shebang script without .sh suffix must be rejected by open");
        QVERIFY2(Integrations::perform("open", {{"target", "~/Documents/launcher-note"}}).contains("error"),
                 "Risk 4: desktop entry without .desktop suffix must be rejected by open");
        QVERIFY2(Integrations::perform("open", {{"target", "https://trusted.example@evil.example/path"}}).contains("error"),
                 "Risk 4: URL with embedded userInfo must be rejected");

        // Risk 5: Ancestor of protected XDG directory and .env.* / kubeconfig credential variants.
        QVERIFY(writeFile(gHomeDir + "/Documents/prod.env.local", "SECRET=1\n", 0644));
        QVERIFY(writeFile(gHomeDir + "/Documents/kubeconfig", "apiVersion: v1\n", 0644));
        QVERIFY2(Integrations::perform("open", {{"target", "~/Documents/prod.env.local"}}).contains("error"),
                 "Risk 5: .env.local variant must be blocked");
        QVERIFY2(Integrations::perform("open", {{"target", "~/Documents/kubeconfig"}}).contains("error"),
                 "Risk 5: kubeconfig must be blocked");

        const auto savedStateHome = qEnvironmentVariable("XDG_STATE_HOME");
        const auto customStateParent = gHomeDir + "/ProtectedParent";
        const auto customStateDir = customStateParent + "/state";
        QVERIFY(QDir().mkpath(customStateDir));
        QVERIFY(writeFile(customStateDir + "/keep.txt", "state"));
        qputenv("XDG_STATE_HOME", customStateDir.toUtf8());
        const auto moveAncestor = Integrations::perform("move_files", {
            {"paths", QJsonArray{"~/ProtectedParent"}},
            {"destination", "~/Work"}
        });
        const auto trashAncestor = Integrations::perform("trash_files", {
            {"paths", QJsonArray{"~/ProtectedParent"}}
        });
        qputenv("XDG_STATE_HOME", savedStateHome.toUtf8());
        QVERIFY2(moveAncestor.contains("error"), "Risk 5: moving ancestor of protected XDG dir must fail");
        QVERIFY2(trashAncestor.contains("error"), "Risk 5: trashing ancestor of protected XDG dir must fail");
        QVERIFY(QFile::exists(customStateDir + "/keep.txt"));

        // Risk 6: bsdtar @-prefix filename handling in zip_files.
        const QString systemBsdtar = QFile::exists("/usr/bin/bsdtar") ? "/usr/bin/bsdtar" : "/bin/bsdtar";
        QVERIFY(QFile::exists(systemBsdtar));
        const auto binBsdtar = gBinDir + "/bsdtar";
        QCOMPARE(::symlink(QFile::encodeName(systemBsdtar).constData(), QFile::encodeName(binBsdtar).constData()), 0);
        QVERIFY(writeFile(gHomeDir + "/Work/@report.txt", "at-prefix content"));
        const auto atZip = Integrations::perform("zip_files", {
            {"paths", QJsonArray{"~/Work/@report.txt"}},
            {"destination", "~/Work/Archives/at-report.zip"}
        });
        QFile::remove(binBsdtar);
        QVERIFY2(!atZip.contains("error"), qPrintable("Risk 6: @-prefix file failed to zip: " + atZip["error"].toString()));

        // Clean up extra test shortcuts/apps so later tests stay clean.
        for (const auto *f : {"wrapper-evil.desktop", "python-evil.desktop", "kitty-evil.desktop", "dbus-evil.desktop", "misleading-alias.desktop"})
            QFile::remove(shortcutsDir + '/' + QLatin1String(f));
        QFile::remove(appsDir + "/flatpak-bitwarden.desktop");
        for (const auto *bin : {"nohup", "python3", "kitty", "flatpak"})
            QFile::remove(gBinDir + '/' + QLatin1String(bin));
    }

    void statusTestAndShortcutApprovalBinding() {
        const auto shortcutsDir = gXdgConfigDir + "/hexpert/shortcuts";
        const auto contactsDir = gXdgDataDir + "/hexpert/contacts";
        const auto recorder = gBinDir + "/record-launch";

        // 1. status() after setup matches tool availability and reports counts/handlers.
        const auto st = Integrations::status();
        for (const auto &k : QStringList{"finder", "spotlight", "contacts", "mail", "messages", "shortcuts"}) {
            QCOMPARE(st[k].toObject()["available"].toBool(), true);
            QVERIFY(!Integrations::tools({{k, true}}).isEmpty());
        }
        QCOMPARE(st["finder"].toObject()["fileManager"].toBool(), true);
        QCOMPARE(st["finder"].toObject()["handler"].toString(), QString("Fixture Files"));
        QCOMPARE(st["finder"].toObject()["code"].toString(), QString("missing_optional"));
        QCOMPARE(st["finder"].toObject()["fileManagerBlocked"].toBool(), false);
        QCOMPARE(st["contacts"].toObject()["count"].toInt(), 1);
        QCOMPARE(st["mail"].toObject()["handler"].toString(), QString("Fixture Mail"));
        QCOMPARE(st["messages"].toObject()["sms"].toBool(), true);
        QCOMPARE(st["messages"].toObject()["xmpp"].toBool(), true);
        QCOMPARE(st["messages"].toObject()["smsHandler"].toString(), QString("Fixture SMS"));
        QCOMPARE(st["messages"].toObject()["xmppHandler"].toString(), QString("Fixture XMPP"));
        QCOMPARE(st["shortcuts"].toObject()["count"].toInt(), 1);
        QVERIFY(st["shortcuts"].toObject()["skipped"].toInt() >= 1);

        // 2. test() verifies every integration read-only with ZERO process launches and ZERO personal data.
        clearLaunchLog();
        for (const auto &k : QStringList{"finder", "spotlight", "contacts", "mail", "messages", "shortcuts"}) {
            const auto res = Integrations::test(k);
            QVERIFY2(res["ok"].toBool(), qPrintable(k + ": " + res["error"].toString()));
            const auto json = QString::fromUtf8(QJsonDocument(res).toJson(QJsonDocument::Compact));
            QVERIFY2(!json.contains("Ana Lima", Qt::CaseInsensitive), qPrintable(k + " leaked contact name: " + json));
            QVERIFY2(!json.contains("José", Qt::CaseInsensitive), qPrintable(k + " leaked contact name: " + json));
            QVERIFY2(!json.contains("ana@example.com", Qt::CaseInsensitive), qPrintable(k + " leaked email: " + json));
            QVERIFY2(!json.contains("99999"), qPrintable(k + " leaked phone: " + json));
            QVERIFY2(!json.contains("friends.vcf"), qPrintable(k + " leaked vcf filename: " + json));
            QVERIFY2(!json.contains("Focus Mode"), qPrintable(k + " leaked shortcut name: " + json));
            QVERIFY2(!json.contains("readme.txt"), qPrintable(k + " leaked filename: " + json));
        }
        QCOMPARE(Integrations::test("finder")["handler"].toString(), QString("Fixture Files"));
        QCOMPARE(Integrations::test("finder")["code"].toString(), QString("missing_optional"));
        QCOMPARE(Integrations::test("contacts")["count"].toInt(), 1);
        QCOMPARE(Integrations::test("messages")["smsHandler"].toString(), QString("Fixture SMS"));
        QCOMPARE(Integrations::test("messages")["xmppHandler"].toString(), QString("Fixture XMPP"));
        QVERIFY2(!QFile::exists(gLaunchLog), "Integrations::test must never launch any process");

        // 3. Shortcut approval binding: inspectShortcut -> runShortcut verifies digest and blocks mid-approval changes.
        const auto inspected = Integrations::inspectShortcut("focus mode");
        QVERIFY2(inspected["ok"].toBool(), qPrintable(inspected["error"].toString()));
        QCOMPARE(inspected["name"].toString(), QString("Focus Mode"));
        QCOMPARE(inspected["id"].toString(), QString("focus-mode.desktop"));
        QVERIFY(inspected["command"].toString().contains("shortcut-focus"));
        const auto digest = inspected["digest"].toString();
        QCOMPARE(digest.size(), 64);

        // Filename stem alias is not accepted by inspectShortcut.
        QCOMPARE(Integrations::inspectShortcut("focus-mode")["code"].toString(), QString("shortcut_not_found"));

        // Invalid/missing digest must fail without launching.
        clearLaunchLog();
        QCOMPARE(Integrations::runShortcut("Focus Mode", "")["code"].toString(), QString("invalid_digest"));
        QCOMPARE(Integrations::runShortcut("Focus Mode", "deadbeef")["code"].toString(), QString("invalid_digest"));
        QVERIFY(!QFile::exists(gLaunchLog));

        // Matching digest launches cleanly.
        const auto ranBound = Integrations::runShortcut("Focus Mode", digest);
        QVERIFY2(ranBound["ok"].toBool(), qPrintable(ranBound["error"].toString()));
        QCOMPARE(ranBound["digest"].toString(), digest);
        QVERIFY(waitForLaunchLog("shortcut-focus").contains("shortcut-focus"));

        // Modifying shortcut definition after approval MUST fail with shortcut_changed and NOT launch.
        const auto shortcutFile = shortcutsDir + "/focus-mode.desktop";
        QVERIFY(writeFile(shortcutFile,
            ("[Desktop Entry]\nType=Application\nName=Focus Mode\nExec=" + recorder + " shortcut-tampered\n").toUtf8(), 0644));
        clearLaunchLog();
        const auto tampered = Integrations::runShortcut("Focus Mode", digest);
        QVERIFY(tampered.contains("error"));
        QCOMPARE(tampered["code"].toString(), QString("shortcut_changed"));
        QVERIFY(!QFile::exists(gLaunchLog));

        // Duplicate shortcut Name must be rejected as ambiguous.
        QVERIFY(writeFile(shortcutsDir + "/focus-dup.desktop",
            ("[Desktop Entry]\nType=Application\nName=Focus Mode\nExec=" + recorder + " dup\n").toUtf8(), 0644));
        QCOMPARE(Integrations::inspectShortcut("Focus Mode")["code"].toString(), QString("shortcut_ambiguous"));
        QFile::remove(shortcutsDir + "/focus-dup.desktop");

        // Shortcut with unsafe Path=/etc must be rejected.
        QVERIFY(writeFile(shortcutsDir + "/bad-workdir.desktop",
            ("[Desktop Entry]\nType=Application\nName=Bad Workdir\nPath=/etc\nExec=" + recorder + " wd\n").toUtf8(), 0644));
        QCOMPARE(Integrations::inspectShortcut("Bad Workdir")["code"].toString(), QString("shortcut_not_found"));
        QFile::remove(shortcutsDir + "/bad-workdir.desktop");

        // Restore original focus-mode.desktop.
        QVERIFY(writeFile(shortcutFile,
            ("[Desktop Entry]\nType=Application\nName=Focus Mode\nExec=" + recorder + " shortcut-focus\n").toUtf8(), 0644));

        // 4. Error codes for unsafe dir permissions, corrupt contacts, and blocked mail handler.
        QVERIFY(::chmod(QFile::encodeName(contactsDir).constData(), 0777) == 0);
        QCOMPARE(Integrations::status()["contacts"].toObject()["code"].toString(), QString("contacts_dir_unsafe"));
        QCOMPARE(Integrations::test("contacts")["code"].toString(), QString("contacts_dir_unsafe"));
        QVERIFY(::chmod(QFile::encodeName(contactsDir).constData(), 0700) == 0);

        // Corrupt-only contacts file passes stat check but fails test("contacts") with contacts_invalid.
        const auto friendsVcf = contactsDir + "/friends.vcf";
        QFile origFriends(friendsVcf);
        QVERIFY(origFriends.open(QIODevice::ReadOnly));
        const auto friendsBackup = origFriends.readAll();
        origFriends.close();
        QVERIFY(writeFile(friendsVcf, "not a vcard file at all\n", 0600));
        QCOMPARE(Integrations::test("contacts")["code"].toString(), QString("contacts_invalid"));
        QVERIFY(writeFile(friendsVcf, friendsBackup, 0600));

        // Blocked default mailto, file manager, and messaging handlers report blocked state without leaking blocked names.
        const auto mimePath = gXdgConfigDir + "/mimeapps.list";
        QFile origMime(mimePath);
        QVERIFY(origMime.open(QIODevice::ReadOnly));
        const auto mimeBackup = origMime.readAll();
        origMime.close();

        QByteArray badMime = mimeBackup;
        badMime.replace("x-scheme-handler/mailto=fixture-mail.desktop", "x-scheme-handler/mailto=evil-shell.desktop");
        badMime.replace("inode/directory=fixture-files.desktop", "inode/directory=evil-shell.desktop");
        badMime.replace("x-scheme-handler/xmpp=fixture-xmpp.desktop", "x-scheme-handler/xmpp=evil-shell.desktop");
        QVERIFY(writeFile(mimePath, badMime, 0644));
        QJsonObject partialBlocked;
        QVERIFY(QTest::qWaitFor([&] {
            partialBlocked = Integrations::status();
            return !partialBlocked["finder"].toObject()["fileManager"].toBool()
                && !partialBlocked["mail"].toObject()["available"].toBool();
        }, 2000));
        QCOMPARE(partialBlocked["mail"].toObject()["available"].toBool(), false);
        QCOMPARE(partialBlocked["mail"].toObject()["code"].toString(), QString("mail_handler_blocked"));
        QVERIFY(!partialBlocked["mail"].toObject().contains("handler"));
        QCOMPARE(Integrations::test("mail")["code"].toString(), QString("mail_handler_blocked"));

        QCOMPARE(partialBlocked["finder"].toObject()["available"].toBool(), true);
        QCOMPARE(partialBlocked["finder"].toObject()["code"].toString(), QString("missing_optional"));
        QCOMPARE(partialBlocked["finder"].toObject()["fileManager"].toBool(), false);
        QCOMPARE(partialBlocked["finder"].toObject()["fileManagerBlocked"].toBool(), true);
        QVERIFY(!partialBlocked["finder"].toObject().contains("handler"));
        const auto finderBlockedTest = Integrations::test("finder");
        QCOMPARE(finderBlockedTest["ok"].toBool(), true);
        QCOMPARE(finderBlockedTest["code"].toString(), QString("missing_optional"));
        QCOMPARE(finderBlockedTest["fileManagerBlocked"].toBool(), true);
        QVERIFY(!finderBlockedTest.contains("handler"));

        QCOMPARE(partialBlocked["messages"].toObject()["available"].toBool(), true);
        QCOMPARE(partialBlocked["messages"].toObject()["code"].toString(), QString("ready"));
        QCOMPARE(partialBlocked["messages"].toObject()["sms"].toBool(), true);
        QCOMPARE(partialBlocked["messages"].toObject()["smsHandler"].toString(), QString("Fixture SMS"));
        QCOMPARE(partialBlocked["messages"].toObject()["xmpp"].toBool(), false);
        QCOMPARE(partialBlocked["messages"].toObject()["xmppBlocked"].toBool(), true);
        QVERIFY(!partialBlocked["messages"].toObject().contains("xmppHandler"));

        badMime.replace("x-scheme-handler/sms=fixture-sms.desktop", "x-scheme-handler/sms=evil-shell.desktop");
        QVERIFY(writeFile(mimePath, badMime, 0644));
        QJsonObject allMsgBlocked;
        QVERIFY(QTest::qWaitFor([&] {
            allMsgBlocked = Integrations::status()["messages"].toObject();
            return !allMsgBlocked["available"].toBool();
        }, 2000));
        QCOMPARE(allMsgBlocked["available"].toBool(), false);
        QCOMPARE(allMsgBlocked["code"].toString(), QString("messages_handler_blocked"));
        QCOMPARE(allMsgBlocked["smsBlocked"].toBool(), true);
        QCOMPARE(allMsgBlocked["xmppBlocked"].toBool(), true);
        QVERIFY(!allMsgBlocked.contains("smsHandler"));
        QVERIFY(!allMsgBlocked.contains("xmppHandler"));
        QCOMPARE(Integrations::test("messages")["code"].toString(), QString("messages_handler_blocked"));

        // Restored mimeapps + installed archiver makes finder fully ready.
        QVERIFY(writeFile(mimePath, mimeBackup, 0644));
        const QString systemBsdtar = QFile::exists("/usr/bin/bsdtar") ? "/usr/bin/bsdtar" : "/bin/bsdtar";
        QVERIFY(QFile::exists(systemBsdtar));
        const auto binBsdtar = gBinDir + "/bsdtar";
        QCOMPARE(::symlink(QFile::encodeName(systemBsdtar).constData(), QFile::encodeName(binBsdtar).constData()), 0);
        QJsonObject fullFinder;
        QVERIFY(QTest::qWaitFor([&] {
            fullFinder = Integrations::status()["finder"].toObject();
            return fullFinder["fileManager"].toBool();
        }, 2000));
        QCOMPARE(fullFinder["available"].toBool(), true);
        QCOMPARE(fullFinder["code"].toString(), QString("ready"));
        QCOMPARE(fullFinder["fileManager"].toBool(), true);
        QCOMPARE(fullFinder["archiver"].toBool(), true);
        QCOMPARE(fullFinder["handler"].toString(), QString("Fixture Files"));
        QVERIFY(fullFinder["missing"].toArray().isEmpty());
        QFile::remove(binBsdtar);

        // Removing the only valid shortcut leaves invalid ones -> shortcuts_none_valid with skipped count.
        QVERIFY(QFile::remove(shortcutFile));
        const auto noValidShortcuts = Integrations::status()["shortcuts"].toObject();
        QCOMPARE(noValidShortcuts["available"].toBool(), false);
        QCOMPARE(noValidShortcuts["code"].toString(), QString("shortcuts_none_valid"));
        QCOMPARE(noValidShortcuts["count"].toInt(), 0);
        QVERIFY(noValidShortcuts["skipped"].toInt() >= 1);
        const auto noValidShortcutsTest = Integrations::test("shortcuts");
        QCOMPARE(noValidShortcutsTest["code"].toString(), QString("shortcuts_none_valid"));
        QCOMPARE(noValidShortcutsTest["skipped"].toInt(), noValidShortcuts["skipped"].toInt());
        QVERIFY(writeFile(shortcutFile,
            ("[Desktop Entry]\nType=Application\nName=Focus Mode\nExec=" + recorder + " shortcut-focus\n").toUtf8(), 0644));
    }

    void draftEmailAttachments() {
        QVERIFY(installFixtureHandlers());
        const auto doc = gHomeDir + "/Documents/readme.txt";
        const auto utf8Doc = gHomeDir + "/Documents/Relatório-2026.txt";
        QVERIFY(writeFile(doc, "Read the agenda"));
        QVERIFY(writeFile(utf8Doc, "Review"));
        const auto fakeXdgEmail = gBinDir + "/xdg-email";
        const auto mimePath = gXdgConfigDir + "/mimeapps.list";
        const auto appsDir = gXdgDataDir + "/applications";
        const auto recorder = gBinDir + "/record-launch";

        clearLaunchLog();
        const auto emptyAtt = Integrations::perform("draft_email", {
            {"to", QJsonArray{"ana@example.com"}},
            {"subject", "Plain"},
            {"body", "No files"},
            {"attachments", QJsonArray{}}
        });
        QVERIFY2(!emptyAtt.contains("error"), qPrintable(emptyAtt["error"].toString()));
        QVERIFY(waitForLaunchLog("mail mailto:ana@example.com?subject=Plain&body=No%20files")
                    .contains("mail mailto:ana@example.com?subject=Plain&body=No%20files"));

        clearLaunchLog();
        QVERIFY(Integrations::perform("draft_email", {
            {"to", QJsonArray{"ana@example.com"}},
            {"subject", "Files"},
            {"body", "See attached"},
            {"attachments", QJsonArray{"~/Documents/readme.txt"}}
        }).contains("error"));
        QVERIFY(!QFile::exists(gLaunchLog));

        const QByteArray xdgScript =
            "#!/bin/sh\n"
            "line=\"xdg-email|MAILER=${MAILER:-UNSET}\"\n"
            "for a in \"$@\"; do line=\"${line}|${a}\"; done\n"
            "printf '%s\\n' \"$line\" >> \"" + gLaunchLog.toUtf8() + "\"\n";
        QVERIFY(writeFile(fakeXdgEmail, xdgScript, 0755));

        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        QJsonObject decision;
        Actions actions(settings, desktop, habits);
        actions.begin("Draft an email");
        actions.run("draft_email", {{"to", QJsonArray{"ana@example.com"}}, {"subject", "Notes"}, {"body", "Review"},
                                     {"attachments", QJsonArray{doc}}},
                    [&](QJsonObject result) { decision = result; });
        QVERIFY(actions.pending());
        QVERIFY(actions.question().contains("ana@example.com"));
        QVERIFY(actions.detail().contains(doc));
        actions.decline();
        QVERIFY(decision.contains("error"));
        QVERIFY(!QFileInfo::exists(gLaunchLog));

        QEventLoop completed;
        decision = {};
        actions.run("draft_email", {{"to", QJsonArray{"ana@example.com"}}, {"subject", "No attachment"}, {"body", ""}},
                    [&](QJsonObject result) {
                        decision = result;
                        completed.quit();
                    });
        QVERIFY(!actions.pending());
        if (decision.isEmpty()) {
            QTimer::singleShot(5000, &completed, &QEventLoop::quit);
            completed.exec();
        }
        QVERIFY2(decision["ok"].toBool(), qPrintable(decision["error"].toString()));
        QVERIFY(waitForLaunchLog("mail mailto:ana@example.com?subject=No%20attachment")
                    .contains("mail mailto:ana@example.com?subject=No%20attachment"));

        clearLaunchLog();
        qputenv("MAILER", "evil-mailer");
        const auto okAtt = Integrations::perform("draft_email", {
            {"to", QJsonArray{"ana@example.com"}},
            {"subject", "Report"},
            {"body", "Attached."},
            {"attachments", QJsonArray{"~/Documents/readme.txt", utf8Doc, doc}}
        });
        qunsetenv("MAILER");
        QVERIFY2(!okAtt.contains("error"), qPrintable(okAtt["error"].toString()));
        QCOMPARE(okAtt["ok"].toBool(), true);
        QCOMPARE(okAtt["app"].toString(), QString("Fixture Mail"));
        QCOMPARE(okAtt["attachments"].toArray(), QJsonArray({doc, utf8Doc}));
        QCOMPARE(okAtt["attachmentsVerified"].toBool(), false);
        QVERIFY(okAtt["text"].toString().contains("verify", Qt::CaseInsensitive));
        const auto attLog = waitForLaunchLog("mailto:ana@example.com");
        QVERIFY2(attLog.contains("xdg-email|MAILER=UNSET|--utf8|--attach|" + doc + "|--attach|" + utf8Doc
                                 + "|mailto:ana@example.com?subject=Report&body=Attached."),
                 qPrintable(attLog));

        clearLaunchLog();
        const auto injRes = Integrations::perform("draft_email", {
            {"to", QJsonArray{"ana@example.com"}},
            {"subject", "--help"},
            {"body", "--version\n&attach=/etc/passwd"},
            {"attachments", QJsonArray{"~/Documents/readme.txt"}}
        });
        QVERIFY2(!injRes.contains("error"), qPrintable(injRes["error"].toString()));
        const auto injLog = waitForLaunchLog("mailto:ana@example.com");
        QVERIFY2(injLog.contains("|--attach|" + doc
                                 + "|mailto:ana@example.com?subject=--help&body=--version%0A%26attach%3D%2Fetc%2Fpasswd"),
                 qPrintable(injLog));

        const auto localLink = gHomeDir + "/Documents/local-link.txt";
        QCOMPARE(::symlink(QFile::encodeName(doc).constData(), QFile::encodeName(localLink).constData()), 0);
        const auto fifoPath = gHomeDir + "/Documents/pipe.fifo";
        QCOMPARE(::mkfifo(QFile::encodeName(fifoPath).constData(), 0600), 0);
        const auto unreadable = gHomeDir + "/Documents/unreadable.txt";
        QVERIFY(writeFile(unreadable, "secret", 0000));
        const auto quoteFile = gHomeDir + "/Documents/bad'name.txt";
        const auto commaFile = gHomeDir + "/Documents/bad,name.txt";
        const auto slashFile = gHomeDir + "/Documents/bad\\name.txt";
        QVERIFY(writeFile(quoteFile, "x"));
        QVERIFY(writeFile(commaFile, "x"));
        QVERIFY(writeFile(slashFile, "x"));

        QStringList badAttachments{
            "file:///etc/passwd",
            "https://example.com/report.pdf",
            "Documents/readme.txt",
            "/etc/passwd",
            gBaseDir + "/outside.txt",
            gHomeDir + "/Documents/escape-link",
            localLink,
            fifoPath,
            "~/Documents",
            "~/Documents/missing.txt",
            "~/.bashrc",
            "~/.ssh/id_rsa",
            "~/Documents/.env",
            "~/Documents/server.pem",
            "~/Documents/secrets.json",
            "~/Documents/kubeconfig",
            "~/Documents/prod.env.local",
            "~/.config/hexpert/config.json",
            quoteFile,
            commaFile,
            slashFile
        };
        if (::geteuid() != 0)
            badAttachments.append(unreadable);

        clearLaunchLog();
        for (const auto &bad : badAttachments) {
            QVERIFY2(Integrations::perform("draft_email", {
                {"to", QJsonArray{"ana@example.com"}},
                {"subject", "Hi"},
                {"body", "Body"},
                {"attachments", QJsonArray{bad}}
            }).contains("error"), qPrintable(bad));
        }
        QJsonArray tooMany;
        for (int i = 0; i < 11; ++i)
            tooMany.append(doc);
        QVERIFY(Integrations::perform("draft_email", {
            {"to", QJsonArray{"ana@example.com"}},
            {"subject", "Hi"},
            {"body", "Body"},
            {"attachments", tooMany}
        }).contains("error"));
        QVERIFY(!QFile::exists(gLaunchLog));

        QFile origMime(mimePath);
        QVERIFY(origMime.open(QIODevice::ReadOnly));
        const auto mimeBackup = origMime.readAll();
        origMime.close();

        QVERIFY(writeFile(appsDir + "/term-mail.desktop",
            ("[Desktop Entry]\nType=Application\nName=Term Mail\nTerminal=true\nExec=" + recorder + " tmail %u\nMimeType=x-scheme-handler/mailto;\n").toUtf8(), 0644));
        QVERIFY(writeFile(appsDir + "/web-mail.desktop",
            ("[Desktop Entry]\nType=Application\nName=Web Mail\nExec=" + recorder + " --app=https://mail.example %u\nMimeType=x-scheme-handler/mailto;\n").toUtf8(), 0644));

        for (const auto &pair : QList<QPair<QString, QString>>{
                 {"fixture-browser.desktop", "Fixture Browser"},
                 {"term-mail.desktop", "Term Mail"},
                 {"web-mail.desktop", "Web Mail"}}) {
            QByteArray mime = mimeBackup;
            mime.replace("x-scheme-handler/mailto=fixture-mail.desktop",
                         ("x-scheme-handler/mailto=" + pair.first).toUtf8());
            QVERIFY(writeFile(mimePath, mime, 0644));
            QVERIFY(QTest::qWaitFor([&] {
                return Integrations::status()["mail"].toObject()["handler"].toString() == pair.second;
            }, 2000));
            clearLaunchLog();
            QVERIFY2(Integrations::perform("draft_email", {
                {"to", QJsonArray{"ana@example.com"}},
                {"subject", "Hi"},
                {"body", "Body"},
                {"attachments", QJsonArray{"~/Documents/readme.txt"}}
            }).contains("error"), qPrintable(pair.first));
            QVERIFY(!QFile::exists(gLaunchLog));
        }

        QVERIFY(writeFile(mimePath, mimeBackup, 0644));
        QVERIFY(QTest::qWaitFor([] {
            return Integrations::status()["mail"].toObject()["handler"].toString() == "Fixture Mail";
        }, 2000));
        QFile::remove(appsDir + "/term-mail.desktop");
        QFile::remove(appsDir + "/web-mail.desktop");
        QFile::remove(fakeXdgEmail);
        QFile::remove(localLink);
        QFile::remove(fifoPath);
        ::chmod(QFile::encodeName(unreadable).constData(), 0644);
        QFile::remove(unreadable);
        QFile::remove(quoteFile);
        QFile::remove(commaFile);
        QFile::remove(slashFile);
    }

    void boundedOutput() {
        QVERIFY(QDir().mkpath(gHomeDir + "/Many"));
        for (int i = 0; i < 105; ++i)
            QVERIFY(writeFile(QString("%1/Many/item-%2.txt").arg(gHomeDir).arg(i, 3, 10, QChar('0')), "sample"));

        const auto listed = Integrations::perform("list_folder", {{"path", "~/Many"}});
        QVERIFY(!listed.contains("error"));
        QCOMPARE(listed["entries"].toArray().size(), 100);
        QCOMPARE(listed["truncated"].toBool(), true);

        const auto found = Integrations::perform("find_files", {
            {"query", "item-"}, {"folder", "~/Many"}, {"names_only", true}, {"limit", 5}
        });
        QVERIFY(!found.contains("error"));
        QCOMPARE(found["files"].toArray().size(), 5);
        QCOMPARE(found["truncated"].toBool(), true);
    }
};

int main(int argc, char **argv) {
    if (argc == 3 && QByteArray(argv[1]) == "--action-worker") {
        QCoreApplication worker(argc, argv);
        return ActionJob::worker(atoi(argv[2]));
    }
    QTemporaryDir base;
    if (!base.isValid())
        return 1;
    gBaseDir = QFileInfo(base.path()).canonicalFilePath();
    gHomeDir = gBaseDir + "/home";
    gBinDir = gBaseDir + "/bin";
    gXdgDataDir = gBaseDir + "/xdg-data";
    gXdgConfigDir = gBaseDir + "/xdg-config";
    gLaunchLog = gBaseDir + "/launched.log";
    const QString tmpDir = gBaseDir + "/tmp";
    const QString cacheDir = gBaseDir + "/xdg-cache";
    const QString stateDir = gBaseDir + "/xdg-state";
    const QString runtimeDir = gBaseDir + "/runtime";

    for (const auto &d : {gHomeDir, gBinDir, gXdgDataDir, gXdgConfigDir, tmpDir, cacheDir, stateDir, runtimeDir}) {
        if (!QDir().mkpath(d))
            return 1;
    }
    ::chmod(QFile::encodeName(runtimeDir).constData(), 0700);

    qputenv("HOME", gHomeDir.toUtf8());
    qputenv("TMPDIR", tmpDir.toUtf8());
    qputenv("PATH", gBinDir.toUtf8());
    qputenv("XDG_DATA_HOME", gXdgDataDir.toUtf8());
    qputenv("XDG_DATA_DIRS", gXdgDataDir.toUtf8());
    qputenv("XDG_CONFIG_HOME", gXdgConfigDir.toUtf8());
    qputenv("XDG_CONFIG_DIRS", gXdgConfigDir.toUtf8());
    qputenv("XDG_CACHE_HOME", cacheDir.toUtf8());
    qputenv("XDG_STATE_HOME", stateDir.toUtf8());
    qputenv("XDG_RUNTIME_DIR", runtimeDir.toUtf8());
    qputenv("GIO_USE_VFS", "local");
    qunsetenv("DBUS_SESSION_BUS_ADDRESS");
    qunsetenv("HYPRLAND_INSTANCE_SIGNATURE");
    qunsetenv("DISPLAY");
    qunsetenv("WAYLAND_DISPLAY");

    QCoreApplication app(argc, argv);
    IntegrationsTest tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "integrations_test.moc"
