#include "terminal.h"

#include <QDir>
#include <QFile>
#include <QHash>
#include <QSet>
#include <algorithm>
#include <fcntl.h>
#include <sys/sysmacros.h>
#include <termios.h>
#include <unistd.h>

namespace {
struct Process {
    QByteArray name;
    qint64 parent = 0;
    qint64 group = 0;
    dev_t tty = 0;
    qint64 foreground = 0;
};

// These ask for passwords in raw mode, or show a session whose own terminal can't be checked from here.
const QSet<QByteArray> opaque{"sudo", "su", "doas", "ssh", "mosh-client", "telnet", "tmux", "tmux: client", "screen", "zellij",
    "docker", "podman", "kubectl", "gpg", "pinentry", "pinentry-curses", "pinentry-tty", "systemd-ask-pas", "op", "bw"};

QHash<qint64, Process> processes() {
    QHash<qint64, Process> result;
    for (const auto &entry : QDir("/proc").entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        bool numeric = false;
        const auto pid = entry.toLongLong(&numeric);
        QFile file("/proc/" + entry + "/stat");
        if (!numeric || !file.open(QIODevice::ReadOnly))
            continue;
        const auto stat = file.readAll();
        const auto open = stat.indexOf('('), close = stat.lastIndexOf(')');
        const auto fields = stat.mid(close + 2).split(' ');
        if (open >= 0 && close > open && fields.size() > 5)
            result.insert(pid, {stat.mid(open + 1, close - open - 1), fields[1].toLongLong(), fields[2].toLongLong(),
                                dev_t(fields[4].toUInt()), fields[5].toLongLong()});
    }
    return result;
}

QList<Process> sessions(qint64 pid) {
    const auto all = processes();
    const auto own = all.value(pid).tty;
    QList<Process> result;
    for (const auto &process : all) {
        if (!process.tty || process.tty == own)
            continue;
        auto parent = process.parent;
        for (int depth = 0; parent > 1 && parent != pid && depth < 64; ++depth)
            parent = all.value(parent).parent;
        if (parent == pid)
            result.append(process);
    }
    return result;
}

// A password prompt reads whole lines without showing them. Shells and full-screen apps read key by key.
bool hidesTyping(const Process &process) {
    const int tty = ::open(qPrintable(QString("/dev/pts/%1").arg(minor(process.tty))), O_RDONLY | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (tty < 0)
        return false;
    termios mode{};
    const bool known = tcgetattr(tty, &mode) == 0;
    ::close(tty);
    return known && (mode.c_lflag & ICANON) && !(mode.c_lflag & ECHO);
}
}

bool Terminal::asksForPassword(qint64 pid) {
    const auto running = sessions(pid);
    return std::any_of(running.begin(), running.end(), hidesTyping);
}

bool Terminal::acceptsText(qint64 pid) {
    const auto running = sessions(pid);
    return !running.isEmpty() && std::none_of(running.begin(), running.end(), [](const Process &process) {
        return (process.group == process.foreground && opaque.contains(process.name)) || hidesTyping(process);
    });
}
