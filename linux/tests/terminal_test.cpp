#include "terminal.h"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <csignal>
#include <pty.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

class Shell {
public:
    explicit Shell(const QByteArray &program, tcflag_t off = 0) {
        termios mode{};
        cfmakeraw(&mode);
        mode.c_lflag = (ICANON | ECHO | ISIG) & ~off;
        m_pid = forkpty(&m_pty, nullptr, &mode, nullptr);
        if (m_pid == 0) {
            execl(program.constData(), program.constData(), "30", nullptr);
            _exit(127);
        }
    }
    ~Shell() {
        if (m_pid <= 0)
            return;
        kill(m_pid, SIGKILL);
        waitpid(m_pid, nullptr, 0);
        close(m_pty);
    }
    bool runs(const QByteArray &name) const {
        return QTest::qWaitFor([&] {
            QFile comm(QString("/proc/%1/comm").arg(m_pid));
            return comm.open(QIODevice::ReadOnly) && comm.readAll().trimmed() == name;
        });
    }

private:
    pid_t m_pid = -1;
    int m_pty = -1;
};

class TerminalTest : public QObject {
    Q_OBJECT

private slots:
    void pastesOnlyWhereNoSessionCanHideAPassword() {
        const auto self = QCoreApplication::applicationPid();
        QVERIFY(!Terminal::acceptsText(self));

        Shell shell("/usr/bin/sleep", ICANON | ECHO);
        QVERIFY(shell.runs("sleep"));
        QVERIFY(Terminal::acceptsText(self));
        QVERIFY(!Terminal::asksForPassword(self));
        {
            Shell prompt("/usr/bin/sleep", ECHO);
            QVERIFY(prompt.runs("sleep"));
            QVERIFY(!Terminal::acceptsText(self));
            QVERIFY(Terminal::asksForPassword(self));
        }
        QTemporaryDir folder;
        const auto remote = folder.filePath("ssh");
        QVERIFY(QFile::link("/usr/bin/sleep", remote));
        {
            Shell ssh(QFile::encodeName(remote), ICANON | ECHO);
            QVERIFY(ssh.runs("ssh"));
            QVERIFY(!Terminal::acceptsText(self));
            QVERIFY(!Terminal::asksForPassword(self));
        }
        QVERIFY(Terminal::acceptsText(self));
    }
};

QTEST_GUILESS_MAIN(TerminalTest)
#include "terminal_test.moc"
