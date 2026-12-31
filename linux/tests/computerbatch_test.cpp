#include "helperprocess.h"
#include "actions.h"
#include "appfocus.h"
#include "computerbatch.h"
#include "computeruse.h"
#include "desktop.h"
#include "habits.h"
#include "localtask.h"
#include "router.h"
#include "settings.h"
#include "windowdriver.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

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

// Minimal in-process Wayland idle-notify v2 server so real InputGuard::arm() and takeover() run without a compositor.
class FakeWaylandIdleServer {
public:
    bool start(const QString &runtimeDir, const QString &displayName) {
        m_socketPath = runtimeDir + QLatin1Char('/') + displayName;
        QFile::remove(m_socketPath);

        m_listenFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (m_listenFd < 0)
            return false;

        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        const auto utf8 = QFile::encodeName(m_socketPath);
        if (static_cast<size_t>(utf8.size()) >= sizeof(addr.sun_path)) {
            ::close(m_listenFd);
            m_listenFd = -1;
            return false;
        }
        std::memcpy(addr.sun_path, utf8.constData(), static_cast<size_t>(utf8.size()) + 1);
        if (::bind(m_listenFd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0
            || ::listen(m_listenFd, 4) != 0) {
            ::close(m_listenFd);
            m_listenFd = -1;
            return false;
        }
        if (::pipe(m_wakePipe) != 0) {
            ::close(m_listenFd);
            m_listenFd = -1;
            return false;
        }

        m_running.store(true);
        m_thread = std::thread([this] { serve(); });
        return true;
    }

    ~FakeWaylandIdleServer() {
        stop();
    }

    bool triggerTakeover() {
        std::lock_guard<std::mutex> lock(m_mu);
        if (m_clientFd < 0 || m_idleId == 0)
            return false;
        const uint32_t msg[2] = {m_idleId, (8u << 16) | 1u}; // ext_idle_notification_v1::resumed
        return ::send(m_clientFd, msg, sizeof(msg), MSG_NOSIGNAL) == static_cast<ssize_t>(sizeof(msg));
    }

    void settle() {
        std::lock_guard<std::mutex> lock(m_mu);
        const uint32_t msg[2] = {m_idleId, 8u << 16}; // ext_idle_notification_v1::idled
        if (m_idleId)
            sendAll(m_clientFd, msg, sizeof(msg));
    }

    void stop() {
        if (!m_running.exchange(false))
            return;
        if (m_wakePipe[1] >= 0) {
            const char b = 'q';
            (void)::write(m_wakePipe[1], &b, 1);
        }
        if (m_thread.joinable())
            m_thread.join();
        {
            std::lock_guard<std::mutex> lock(m_mu);
            if (m_clientFd >= 0) {
                ::close(m_clientFd);
                m_clientFd = -1;
            }
            m_idleId = 0;
        }
        if (m_listenFd >= 0) {
            ::close(m_listenFd);
            m_listenFd = -1;
        }
        for (int &fd : m_wakePipe) {
            if (fd >= 0) {
                ::close(fd);
                fd = -1;
            }
        }
        if (!m_socketPath.isEmpty())
            QFile::remove(m_socketPath);
    }

private:
    static void appendWord(std::vector<uint8_t> &buf, uint32_t w) {
        const size_t pos = buf.size();
        buf.resize(pos + 4);
        std::memcpy(buf.data() + pos, &w, 4);
    }

    static void appendString(std::vector<uint8_t> &buf, const char *s) {
        const uint32_t len = static_cast<uint32_t>(std::strlen(s) + 1);
        appendWord(buf, len);
        const uint32_t padded = (len + 3u) & ~3u;
        const size_t pos = buf.size();
        buf.resize(pos + padded, 0);
        std::memcpy(buf.data() + pos, s, len);
    }

    static void sendAll(int fd, const void *data, size_t size) {
        const auto *ptr = static_cast<const uint8_t *>(data);
        size_t sent = 0;
        while (sent < size) {
            const ssize_t n = ::send(fd, ptr + sent, size - sent, MSG_NOSIGNAL);
            if (n <= 0)
                return;
            sent += static_cast<size_t>(n);
        }
    }

    static void sendGlobal(int fd, uint32_t registryId, uint32_t name, const char *iface, uint32_t version) {
        std::vector<uint8_t> pkt;
        appendWord(pkt, registryId);
        appendWord(pkt, 0); // patched with (size << 16) | 0
        appendWord(pkt, name);
        appendString(pkt, iface);
        appendWord(pkt, version);
        const uint32_t hdr = (static_cast<uint32_t>(pkt.size()) << 16) | 0u;
        std::memcpy(pkt.data() + 4, &hdr, 4);
        sendAll(fd, pkt.data(), pkt.size());
    }

    void serve() {
        uint32_t registryId = 0;
        uint32_t notifierId = 0;
        std::vector<uint8_t> rx;

        while (m_running.load()) {
            pollfd fds[3]{};
            nfds_t nfds = 0;
            fds[nfds++] = {m_wakePipe[0], POLLIN, 0};
            fds[nfds++] = {m_listenFd, POLLIN, 0};
            int cfd = -1;
            {
                std::lock_guard<std::mutex> lock(m_mu);
                cfd = m_clientFd;
            }
            if (cfd >= 0)
                fds[nfds++] = {cfd, POLLIN, 0};

            const int rc = ::poll(fds, nfds, 100);
            if (rc <= 0)
                continue;
            if (fds[0].revents & POLLIN)
                break;

            if (fds[1].revents & POLLIN) {
                const int accepted = ::accept4(m_listenFd, nullptr, nullptr, SOCK_CLOEXEC);
                if (accepted >= 0) {
                    std::lock_guard<std::mutex> lock(m_mu);
                    if (m_clientFd >= 0)
                        ::close(m_clientFd);
                    m_clientFd = accepted;
                    m_idleId = 0;
                    registryId = 0;
                    notifierId = 0;
                    rx.clear();
                }
            }

            if (cfd >= 0 && nfds == 3 && (fds[2].revents & (POLLIN | POLLHUP | POLLERR))) {
                uint8_t chunk[1024];
                const ssize_t n = ::recv(cfd, chunk, sizeof(chunk), 0);
                if (n <= 0) {
                    std::lock_guard<std::mutex> lock(m_mu);
                    if (m_clientFd == cfd) {
                        ::close(m_clientFd);
                        m_clientFd = -1;
                        m_idleId = 0;
                    }
                    rx.clear();
                    continue;
                }
                rx.insert(rx.end(), chunk, chunk + n);

                size_t offset = 0;
                while (rx.size() - offset >= 8) {
                    uint32_t objId = 0;
                    uint32_t word1 = 0;
                    std::memcpy(&objId, rx.data() + offset, 4);
                    std::memcpy(&word1, rx.data() + offset + 4, 4);
                    const uint32_t msgSize = word1 >> 16;
                    const uint32_t opcode = word1 & 0xffffu;
                    if (msgSize < 8 || (msgSize % 4) != 0) {
                        offset = rx.size();
                        break;
                    }
                    if (rx.size() - offset < msgSize)
                        break;

                    const uint8_t *payload = rx.data() + offset + 8;
                    const uint32_t payloadLen = msgSize - 8;

                    if (objId == 1 && opcode == 0 && payloadLen >= 4) {
                        // wl_display::sync(new_id cb)
                        uint32_t cbId = 0;
                        std::memcpy(&cbId, payload, 4);
                        const uint32_t done[3] = {cbId, (12u << 16) | 0u, 0u};
                        const uint32_t del[3] = {1u, (12u << 16) | 1u, cbId};
                        sendAll(cfd, done, sizeof(done));
                        sendAll(cfd, del, sizeof(del));
                    } else if (objId == 1 && opcode == 1 && payloadLen >= 4) {
                        // wl_display::get_registry(new_id registry)
                        std::memcpy(&registryId, payload, 4);
                        sendGlobal(cfd, registryId, 1, "wl_seat", 1);
                        sendGlobal(cfd, registryId, 2, "ext_idle_notifier_v1", 2);
                    } else if (registryId != 0 && objId == registryId && opcode == 0 && payloadLen >= 16) {
                        // wl_registry::bind(uint name, string iface, uint version, new_id id)
                        uint32_t name = 0;
                        uint32_t strLen = 0;
                        std::memcpy(&name, payload, 4);
                        std::memcpy(&strLen, payload + 4, 4);
                        const uint32_t padded = (strLen + 3u) & ~3u;
                        if (8u + padded + 8u <= payloadLen) {
                            uint32_t newId = 0;
                            std::memcpy(&newId, payload + 8u + padded + 4u, 4);
                            if (name == 2)
                                notifierId = newId;
                        }
                    } else if (notifierId != 0 && objId == notifierId && opcode == 2 && payloadLen >= 12) {
                        // ext_idle_notifier_v1::get_input_idle_notification(new_id id, uint timeout, object seat)
                        uint32_t newId = 0;
                        std::memcpy(&newId, payload, 4);
                        {
                            std::lock_guard<std::mutex> lock(m_mu);
                            m_idleId = newId;
                        }
                        const uint32_t idled[2] = {newId, (8u << 16) | 0u};
                        sendAll(cfd, idled, sizeof(idled));
                    } else {
                        std::lock_guard<std::mutex> lock(m_mu);
                        if (m_idleId != 0 && objId == m_idleId && opcode == 0) {
                            const uint32_t del[3] = {1u, (12u << 16) | 1u, m_idleId};
                            sendAll(cfd, del, sizeof(del));
                            m_idleId = 0;
                        }
                    }
                    offset += msgSize;
                }
                if (offset > 0)
                    rx.erase(rx.begin(), rx.begin() + static_cast<ptrdiff_t>(offset));
            }
        }
    }

    QString m_socketPath;
    int m_listenFd = -1;
    int m_wakePipe[2] = {-1, -1};
    std::atomic<bool> m_running{false};
    std::mutex m_mu;
    int m_clientFd = -1;
    uint32_t m_idleId = 0;
    std::thread m_thread;
};

QJsonObject sampleWindow(qint64 pid, const QString &cls, const QString &title,
                         const QString &address, const QString &stableId, int focusId = 0) {
    return {
        {"address", address},
        {"pid", pid},
        {"class", cls},
        {"initialClass", cls},
        {"title", title},
        {"initialTitle", title},
        {"stableId", stableId},
        {"mapped", true},
        {"hidden", false},
        {"xwayland", false},
        {"acceptsInput", true},
        {"focusHistoryID", focusId},
    };
}

// Stateful fake action worker invoked by real ActionJob ("--action-worker").
int runTestWorker(int resultFd) {
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly))
        return 1;
    const auto raw = input.readLine(512 * 1024);
    if (!raw.endsWith('\n'))
        return 1;
    const auto req = QJsonDocument::fromJson(raw).object();
    const auto tool = req.value(QStringLiteral("tool")).toString();
    const auto args = req.value(QStringLiteral("arguments")).toObject();
    const auto win = req.value(QStringLiteral("window")).toObject();
    const auto winId = win.value(QStringLiteral("window_id")).toString();

    const auto logPath = qEnvironmentVariable("HEXPERT_BATCH_TEST_LOG");
    if (!logPath.isEmpty()) {
        QFile log(logPath);
        if (log.open(QIODevice::WriteOnly | QIODevice::Append)) {
            log.write(QJsonDocument(req).toJson(QJsonDocument::Compact) + '\n');
            log.close();
        }
    }

    const auto statePath = qEnvironmentVariable("HEXPERT_BATCH_TEST_STATE");
    const auto activePath = qEnvironmentVariable("HEXPERT_BATCH_TEST_ACTIVE");
    const auto clientsPath = qEnvironmentVariable("HEXPERT_BATCH_TEST_CLIENTS");

    auto state = QJsonDocument::fromJson(readFile(statePath)).object();
    auto windows = state.value(QStringLiteral("windows")).toObject();
    auto winState = windows.value(winId).toObject();
    const auto saveState = [&] {
        windows.insert(winId, winState);
        state.insert(QStringLiteral("windows"), windows);
        writeFile(statePath, QJsonDocument(state).toJson(QJsonDocument::Compact), 0644);
    };

    QJsonObject reply;
    if (tool == QStringLiteral("computer_focus")) {
        // Update fake active window file to simulate Hyprland focus change.
        const auto clients = QJsonDocument::fromJson(readFile(clientsPath)).array();
        bool found = false;
        for (const QJsonValue item : clients) {
            const auto c = item.toObject();
            if (c.value(QStringLiteral("stableId")).toString() == winId
                || c.value(QStringLiteral("address")).toString() == win.value(QStringLiteral("address")).toString()) {
                writeFile(activePath, QJsonDocument(c).toJson(QJsonDocument::Compact), 0644);
                found = true;
                break;
            }
        }
        reply = found
            ? QJsonObject{{"ok", true}, {"window_id", winId}}
            : QJsonObject{{"error", QStringLiteral("Could not focus this window.")}};
    } else if (tool == QStringLiteral("computer_read")) {
        if (winState.value(QStringLiteral("read_error")).isString()
            && !winState.value(QStringLiteral("read_error")).toString().isEmpty()) {
            reply = {{"error", winState.value(QStringLiteral("read_error")).toString()}};
        } else {
            const auto filter = args.value(QStringLiteral("query")).toString().trimmed().toLower();
            QJsonArray allControls = winState.value(QStringLiteral("controls")).toArray();
            QJsonArray outControls;
            if (filter.isEmpty()) {
                outControls = allControls;
            } else {
                const auto terms = filter.split(QLatin1Char('|'), Qt::SkipEmptyParts);
                for (const QJsonValue item : allControls) {
                    const auto c = item.toObject();
                    const auto hay = (c.value("id").toString() + QLatin1Char(' ')
                                      + c.value(QStringLiteral("name")).toString() + QLatin1Char(' ')
                                      + c.value(QStringLiteral("role")).toString() + QLatin1Char(' ')
                                      + c.value(QStringLiteral("description")).toString()).toLower();
                    for (const auto &t : terms) {
                        if (hay.contains(t)) {
                            outControls.append(c);
                            break;
                        }
                    }
                }
            }
            const auto limit = args.value("max_controls").toInt(300);
            const bool truncated = outControls.size() > limit;
            // A site looks suggestions up, so they arrive a moment after the text.
            const auto arriving = winState.value("arriving").toArray();
            if (!arriving.isEmpty() && filter.isEmpty()) {
                if (winState.value("asked").toBool()) {
                    for (const QJsonValue item : arriving)
                        allControls.append(item);
                    winState.insert("controls", allControls);
                    winState.insert("snapshot", "snap-suggestions");
                    winState.remove("arriving");
                }
                winState.insert("asked", true);
                saveState();
            }
            while (outControls.size() > limit)
                outControls.removeLast();
            QJsonValue focusedVal = QJsonValue::Null;
            for (const QJsonValue item : allControls) {
                const auto c = item.toObject();
                if (c.value(QStringLiteral("focused")).toBool()) {
                    focusedVal = QJsonObject{
                        {"id", c.value(QStringLiteral("id"))},
                        {"name", c.value(QStringLiteral("name"))},
                        {"role", c.value(QStringLiteral("role"))},
                        {"editable", c.value(QStringLiteral("editable")).toBool()},
                    };
                    break;
                }
            }
            reply = {
                {"ok", true},
                {"snapshot", winState.value(QStringLiteral("snapshot")).toString(QStringLiteral("snap-0"))},
                {"window", ComputerUse::summary(win)},
                {"focused", focusedVal},
                {"controls", outControls},
                {"text", winState.value(QStringLiteral("text")).toString()},
                {"truncated", truncated || winState.value(QStringLiteral("truncated")).toBool()},
            };
        }
    } else if (tool == QStringLiteral("computer_click")) {
        const auto id = args.value(QStringLiteral("id")).toString();
        const auto snap = args.value(QStringLiteral("snapshot")).toString();
        const auto liveSnap = winState.value(QStringLiteral("snapshot")).toString(QStringLiteral("snap-0"));
        if (!snap.isEmpty() && snap != liveSnap) {
            reply = {{"error", QStringLiteral("Window state changed since snapshot. Read the window again.")}};
        } else {
            bool found = false;
            auto controls = winState.value(QStringLiteral("controls")).toArray();
            for (int i = 0; i < controls.size(); ++i) {
                auto c = controls.at(i).toObject();
                if (c.value(QStringLiteral("id")).toString() == id) {
                    found = true;
                    if (c.value(QStringLiteral("click_changes_snapshot")).toBool())
                        winState.insert(QStringLiteral("snapshot"), liveSnap + QStringLiteral("-clicked"));
                    if (c.value(QStringLiteral("click_sets_text")).isString())
                        winState.insert(QStringLiteral("text"), c.value(QStringLiteral("click_sets_text")).toString());
                    if (c.value(QStringLiteral("click_switches_active_to")).isString()) {
                        const auto targetId = c.value(QStringLiteral("click_switches_active_to")).toString();
                        const auto clients = QJsonDocument::fromJson(readFile(clientsPath)).array();
                        for (const QJsonValue ci : clients) {
                            const auto co = ci.toObject();
                            if (co.value(QStringLiteral("stableId")).toString() == targetId)
                                writeFile(activePath, QJsonDocument(co).toJson(QJsonDocument::Compact), 0644);
                        }
                    }
                    break;
                }
            }
            saveState();
            reply = found
                ? QJsonObject{{"ok", true}, {"id", id}, {"action", QStringLiteral("click")}}
                : QJsonObject{{"error", QStringLiteral("Control no longer exists or changed. Read the window again.")}};
        }
    } else if (tool == QStringLiteral("computer_type")) {
        const auto id = args.value(QStringLiteral("id")).toString();
        const auto text = args.value(QStringLiteral("text")).toString();
        const bool replace = args.value(QStringLiteral("replace")).toBool();
        auto controls = winState.value(QStringLiteral("controls")).toArray();
        bool updated = false;
        for (int i = 0; i < controls.size(); ++i) {
            auto c = controls.at(i).toObject();
            const bool isTarget = (c.value(QStringLiteral("id")).toString() == id);
            if (isTarget) {
                if (!c.value(QStringLiteral("editable")).toBool()) {
                    reply = {{"error", QStringLiteral("Target field is not a verified safe editable text field.")}};
                    break;
                }
                const auto cur = c.value(QStringLiteral("value")).toString();
                QString nextVal = replace ? text : (cur + text);
                if (c.value(QStringLiteral("corrupt_on_type")).isString())
                    nextVal = c.value(QStringLiteral("corrupt_on_type")).toString();
                c.insert(QStringLiteral("value"), nextVal);
                c.insert(QStringLiteral("empty"), nextVal.isEmpty());
                c.insert(QStringLiteral("length"), nextVal.size());
                c.insert(QStringLiteral("caret"), nextVal.size());
                c.insert(QStringLiteral("focused"), !c.value(QStringLiteral("blur_on_type")).toBool());
                controls[i] = c;
                updated = true;
            } else if (c.value(QStringLiteral("focused")).toBool()) {
                c.insert(QStringLiteral("focused"), false);
                controls[i] = c;
            }
        }
        if (updated) {
            winState.insert(QStringLiteral("controls"), controls);
            winState.insert(QStringLiteral("snapshot"),
                            winState.value(QStringLiteral("snapshot")).toString() + QStringLiteral("-t"));
            saveState();
            reply = {{"ok", true}, {"id", id}, {"length", text.size()}};
        } else if (reply.isEmpty()) {
            reply = {{"error", QStringLiteral("Control no longer exists or changed. Read the window again.")}};
        }
    } else if (tool == QStringLiteral("computer_key")) {
        const auto key = args.value(QStringLiteral("key")).toString();
        if (key == QStringLiteral("return")) {
            auto controls = winState.value(QStringLiteral("controls")).toArray();
            for (int i = 0; i < controls.size(); ++i) {
                auto c = controls.at(i).toObject();
                if (c.value(QStringLiteral("focused")).toBool() && c.value(QStringLiteral("editable")).toBool()) {
                    const auto sent = c.value(QStringLiteral("value")).toString();
                    c.insert(QStringLiteral("value"), QString{});
                    c.insert(QStringLiteral("empty"), true);
                    controls[i] = c;
                    const auto prev = winState.value(QStringLiteral("text")).toString();
                    winState.insert(QStringLiteral("text"), prev.isEmpty() ? sent : (prev + QLatin1Char('\n') + sent));
                    break;
                }
            }
            winState.insert(QStringLiteral("controls"), controls);
            if (const auto page = winState.value("return_opens").toObject(); !page.isEmpty()) {
                for (auto it = page.begin(); it != page.end(); ++it)
                    winState.insert(it.key(), it.value());
                auto active = QJsonDocument::fromJson(readFile(activePath)).object();
                active.insert("title", page.value("title"));
                writeFile(activePath, QJsonDocument(active).toJson(QJsonDocument::Compact), 0644);
                writeFile(clientsPath, QJsonDocument(QJsonArray{active}).toJson(QJsonDocument::Compact), 0644);
            }
            saveState();
        }
        reply = {{"ok", true}, {"key", key}};
    } else if (tool == QStringLiteral("computer_scroll")) {
        reply = {{"ok", true}, {"direction", args.value(QStringLiteral("direction"))}};
    } else if (tool == QStringLiteral("computer_menu")) {
        const auto path = args.value(QStringLiteral("path")).toArray();
        if (!path.isEmpty() && path.last().toString() == QStringLiteral("Export")) {
            winState.insert(QStringLiteral("text"), QStringLiteral("Exported"));
            saveState();
        }
        reply = {{"ok", true}, {"path", path}};
    } else {
        reply = {{"error", QStringLiteral("Unsupported tool.")}};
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
    cat "$HEXPERT_BATCH_TEST_CLIENTS"
    exit 0
fi
if [ "$1" = "-j" ] && [ "$2" = "activewindow" ]; then
    cat "$HEXPERT_BATCH_TEST_ACTIVE"
    exit 0
fi
exit 1
)SH";

} // namespace

class ComputerBatchTest : public QObject {
    Q_OBJECT

private:
    QTemporaryDir m_dir{QDir::tempPath() + QStringLiteral("/cb-XXXXXX")};
    FakeWaylandIdleServer m_wayland;
    QString m_clientsPath;
    QString m_activePath;
    QString m_statePath;
    QString m_logPath;
    QProcess m_notesProc;
    QProcess m_docsProc;
    QProcess m_settingsProc;
    QJsonObject m_notesWin;
    QJsonObject m_docsWin;
    QJsonObject m_settingsWin;

    void setDesktopState(const QJsonArray &clients, const QJsonObject &active) {
        QVERIFY(writeFile(m_clientsPath, QJsonDocument(clients).toJson(QJsonDocument::Compact), 0644));
        QVERIFY(writeFile(m_activePath, QJsonDocument(active).toJson(QJsonDocument::Compact), 0644));
    }

    void setWorkerState(const QJsonObject &windows) {
        QFile::remove(m_logPath);
        QVERIFY(writeFile(m_statePath, QJsonDocument(QJsonObject{{"windows", windows}}).toJson(QJsonDocument::Compact), 0644));
    }

    QList<QJsonObject> workerLog() const {
        QList<QJsonObject> out;
        for (const auto &line : readFile(m_logPath).split('\n')) {
            if (!line.trimmed().isEmpty())
                out.append(QJsonDocument::fromJson(line).object());
        }
        return out;
    }

    QJsonObject runBatchSync(ComputerBatch &batch, const QJsonObject &args, int timeoutMs = 5000) {
        QJsonObject result;
        bool done = false;
        QEventLoop loop;
        QTimer timer;
        timer.setSingleShot(true);
        connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
        timer.start(timeoutMs);
        batch.run(args, [&](QJsonObject reply) {
            result = std::move(reply);
            done = true;
            loop.quit();
        });
        if (!done)
            loop.exec();
        Q_ASSERT(done);
        return result;
    }

private slots:
    void initTestCase() {
        const auto catBin = QStandardPaths::findExecutable(QStringLiteral("cat"));
        QVERIFY(!catBin.isEmpty());
        QVERIFY(m_dir.isValid());

        const auto runtimeDir = m_dir.path();
        QVERIFY(m_wayland.start(runtimeDir, QStringLiteral("w")));

        const auto binDir = m_dir.filePath(QStringLiteral("bin"));
        const auto appsDir = m_dir.filePath(QStringLiteral("data/applications"));
        m_clientsPath = m_dir.filePath(QStringLiteral("clients.json"));
        m_activePath = m_dir.filePath(QStringLiteral("active.json"));
        m_statePath = m_dir.filePath(QStringLiteral("state.json"));
        m_logPath = m_dir.filePath(QStringLiteral("worker.log"));

        const auto notesBin = binDir + QStringLiteral("/example-notes");
        const auto docsBin = binDir + QStringLiteral("/example-docs");
        const auto settingsBin = binDir + QStringLiteral("/systemsettings");
        QVERIFY(copyExecutable(catBin, notesBin));
        QVERIFY(copyExecutable(catBin, docsBin));
        QVERIFY(copyExecutable(catBin, settingsBin));
        QVERIFY(writeFile(binDir + QStringLiteral("/hyprctl"), kFakeHyprctl, 0755));

        auto writeDesktop = [&](const QString &file, const QString &body) {
            return writeFile(appsDir + QLatin1Char('/') + file,
                             (QStringLiteral("[Desktop Entry]\nType=Application\n") + body).toUtf8(), 0644);
        };
        QVERIFY(writeDesktop(QStringLiteral("org.example.Notes.desktop"),
                             QStringLiteral("Name=Example Notes\nExec=%1\nStartupWMClass=ExampleNotes\n").arg(notesBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.example.Docs.desktop"),
                             QStringLiteral("Name=Example Docs\nExec=%1\nStartupWMClass=ExampleDocs\n").arg(docsBin)));
        QVERIFY(writeDesktop(QStringLiteral("org.kde.systemsettings.desktop"),
                             QStringLiteral("Name=System Settings\nExec=%1\nStartupWMClass=systemsettings\n").arg(settingsBin)));

        m_notesProc.start(notesBin);
        m_docsProc.start(docsBin);
        m_settingsProc.start(settingsBin);
        QVERIFY(running(m_notesProc));
        QVERIFY(running(m_docsProc));
        QVERIFY(running(m_settingsProc));

        m_notesWin = sampleWindow(m_notesProc.processId(), QStringLiteral("ExampleNotes"),
                                  QStringLiteral("Notes — Inbox"), QStringLiteral("0x1001"), QStringLiteral("win-notes"), 0);
        m_docsWin = sampleWindow(m_docsProc.processId(), QStringLiteral("ExampleDocs"),
                                 QStringLiteral("Docs — Draft"), QStringLiteral("0x1002"), QStringLiteral("win-docs"), 1);
        m_settingsWin = sampleWindow(m_settingsProc.processId(), QStringLiteral("systemsettings"),
                                     QStringLiteral("System Settings"), QStringLiteral("0x1003"), QStringLiteral("win-settings"), 2);

        qputenv("HOME", m_dir.path().toUtf8());
        qputenv("XDG_CONFIG_HOME", m_dir.filePath(QStringLiteral("config")).toUtf8());
        qputenv("XDG_DATA_HOME", m_dir.filePath(QStringLiteral("datahome")).toUtf8());
        qputenv("XDG_DATA_DIRS", m_dir.filePath(QStringLiteral("data")).toUtf8());
        qputenv("XDG_CACHE_HOME", m_dir.filePath(QStringLiteral("cache")).toUtf8());
        qputenv("XDG_RUNTIME_DIR", runtimeDir.toUtf8());
        qputenv("WAYLAND_DISPLAY", "w");
        qputenv("PATH", (binDir + QLatin1Char(':') + qEnvironmentVariable("PATH")).toUtf8());
        qputenv("HYPRLAND_INSTANCE_SIGNATURE", "isolated-batch-test");
        qputenv("HEXPERT_BATCH_TEST_CLIENTS", m_clientsPath.toUtf8());
        qputenv("HEXPERT_BATCH_TEST_ACTIVE", m_activePath.toUtf8());
        qputenv("HEXPERT_BATCH_TEST_STATE", m_statePath.toUtf8());
        qputenv("HEXPERT_BATCH_TEST_LOG", m_logPath.toUtf8());
        qputenv("GIO_USE_VFS", "local");
        qunsetenv("DBUS_SESSION_BUS_ADDRESS");
    }

    void cleanupTestCase() {
        m_wayland.stop();
        for (auto *p : {&m_notesProc, &m_docsProc, &m_settingsProc}) {
            p->kill();
            p->waitForFinished(2000);
        }
    }

    void schemaAdvertisesOnlyAvailableSafeActions() {
        const auto def = ComputerBatch::definition();
        QCOMPARE(def.value(QStringLiteral("name")).toString(), QStringLiteral("computer_batch"));
        const auto schema = def.value(QStringLiteral("inputSchema")).toObject();
        QCOMPARE(schema.value(QStringLiteral("additionalProperties")).toBool(true), false);
        const auto topProps = schema.value(QStringLiteral("properties")).toObject();
        QVERIFY(topProps.contains(QStringLiteral("window_id")));
        QVERIFY(topProps.contains(QStringLiteral("snapshot")));
        QVERIFY(topProps.contains(QStringLiteral("steps")));
        QVERIFY(topProps.contains("app"));
        QVERIFY(!topProps.contains(QStringLiteral("url")));

        const auto stepSchema = topProps.value(QStringLiteral("steps")).toObject().value(QStringLiteral("items")).toObject();
        QCOMPARE(stepSchema.value(QStringLiteral("additionalProperties")).toBool(true), false);
        const auto stepProps = stepSchema.value(QStringLiteral("properties")).toObject();
        const auto actions = stepProps.value(QStringLiteral("action")).toObject().value(QStringLiteral("enum")).toArray();
        const QStringList expectedActions{
            QStringLiteral("click"), QStringLiteral("type"), QStringLiteral("key"), QStringLiteral("keys"),
            QStringLiteral("scroll"), QStringLiteral("menu"), QStringLiteral("wait"), QStringLiteral("verify"),
            QStringLiteral("focus"),
        };
        QCOMPARE(actions.size(), expectedActions.size());
        for (const auto &a : expectedActions)
            QVERIFY2(actions.contains(a), qPrintable(a));

        for (const auto &forbidden : {QStringLiteral("click_point"), QStringLiteral("drag"), QStringLiteral("hover")})
            QVERIFY(!actions.contains(forbidden));
        QVERIFY(stepProps.contains("app"));
        for (const auto &forbiddenProp : {QStringLiteral("url"), QStringLiteral("x"),
                                          QStringLiteral("y"), QStringLiteral("via"), QStringLiteral("from_x")})
            QVERIFY(!stepProps.contains(forbiddenProp));

        const auto mods = stepProps.value(QStringLiteral("modifiers")).toObject()
            .value(QStringLiteral("items")).toObject().value(QStringLiteral("enum")).toArray();
        QVERIFY(mods.contains(QStringLiteral("ctrl")));
        QVERIFY(mods.contains(QStringLiteral("shift")));
        QVERIFY(mods.contains(QStringLiteral("alt")));
        QVERIFY(!mods.contains(QStringLiteral("cmd")));
    }

    void rejectsInvalidArgsAndPolicyUpfrontWithoutWorkerCalls() {
        QDir(m_dir.filePath(QStringLiteral("config"))).removeRecursively();
        setDesktopState({m_notesWin, m_docsWin}, m_notesWin);
        setWorkerState({});

        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        ComputerBatch batch(actions);

        QVERIFY(settings.save({
            {"privateMode", false},
            {"computerUse", QJsonObject{{"enabled", true}, {"autonomy", "autonomous"}, {"allowInteraction", true}}},
        }));
        QVERIFY(desktop.configure(true));
        actions.begin(QStringLiteral("test batch validation"));

        auto expectReject = [&](const QJsonObject &args, const QString &substr = {}) {
            const auto res = runBatchSync(batch, args);
            QVERIFY2(res.contains(QStringLiteral("error")), qPrintable(QJsonDocument(res).toJson(QJsonDocument::Compact)));
            if (!substr.isEmpty())
                QVERIFY2(res.value(QStringLiteral("error")).toString().contains(substr, Qt::CaseInsensitive),
                         qPrintable(res.value(QStringLiteral("error")).toString()));
            QVERIFY(workerLog().isEmpty());
        };

        // Top-level checks.
        expectReject({{"steps", QJsonArray{}}}, QStringLiteral("30"));
        expectReject({{"app", "Notes"}, {"window_id", "win-notes"}, {"steps", QJsonArray{QJsonObject{{"action", "wait"}}}}}, "one");
        expectReject({{"url", "https://example.com"}, {"steps", QJsonArray{QJsonObject{{"action", "wait"}}}}}, QStringLiteral("Unexpected"));
        expectReject({{"window_id", 123}, {"steps", QJsonArray{QJsonObject{{"action", "wait"}}}}}, QStringLiteral("window_id"));

        // 30-step total budget including expanded keys.
        QJsonArray over30;
        for (int i = 0; i < 29; ++i)
            over30.append(QJsonObject{{"action", "key"}, {"key", "a"}});
        over30.append(QJsonObject{{"action", "keys"}, {"keys", QJsonArray{"b", "c"}}});
        expectReject({{"steps", over30}}, QStringLiteral("30"));

        // Unavailable / insecure actions.
        expectReject({{"steps", QJsonArray{QJsonObject{{"action", "click_point"}, {"x", 10}, {"y", 10}}}}}, QStringLiteral("Unsupported"));
        expectReject({{"steps", QJsonArray{QJsonObject{{"action", "drag"}}}}}, QStringLiteral("Unsupported"));
        expectReject({{"steps", QJsonArray{QJsonObject{{"action", "hover"}}}}}, QStringLiteral("Unsupported"));

        expectReject({{"steps", QJsonArray{QJsonObject{{"action", "focus"}, {"window_id", "win-docs"}}}}}, QStringLiteral("verify"));
        expectReject({{"steps", QJsonArray{
            QJsonObject{{"action", "verify"}, {"text", "OK"}},
            QJsonObject{{"action", "focus"}, {"url", "https://example.com"}},
        }}}, QStringLiteral("Unexpected"));
        expectReject({{"steps", QJsonArray{
            QJsonObject{{"action", "verify"}, {"text", "OK"}},
            QJsonObject{{"action", "focus"}, {"app", "Example Docs"}, {"window_id", "win-docs"}},
        }}}, "one");

        // Click snapshot / targeting rules.
        expectReject({{"steps", QJsonArray{QJsonObject{{"action", "click"}, {"id", "btn-1"}}}}}, QStringLiteral("snapshot"));
        expectReject({{"steps", QJsonArray{QJsonObject{{"action", "click"}, {"element", 0}}}}}, QStringLiteral("snapshot"));
        expectReject({{"steps", QJsonArray{QJsonObject{{"action", "click"}, {"query", "Save"}, {"id", "btn-1"}}}}}, QStringLiteral("only one"));
        expectReject({{"snapshot", "snap-1"}, {"steps", QJsonArray{
            QJsonObject{{"action", "verify"}, {"text", "OK"}},
            QJsonObject{{"action", "focus"}, {"window_id", "win-docs"}},
            QJsonObject{{"action", "click"}, {"id", "btn-docs"}},
        }}}, QStringLiteral("snapshot"));

        // Key / modifier / blocked combo rules.
        expectReject({{"steps", QJsonArray{QJsonObject{{"action", "key"}, {"key", "c"}, {"modifiers", QJsonArray{"cmd"}}}}}}, QStringLiteral("Modifier"));
        expectReject({{"steps", QJsonArray{QJsonObject{{"action", "key"}, {"key", "c"}, {"modifiers", QJsonArray{"option"}}}}}}, QStringLiteral("Modifier"));
        expectReject({{"steps", QJsonArray{QJsonObject{{"action", "key"}, {"key", "f4"}, {"modifiers", QJsonArray{"alt"}}}}}}, QStringLiteral("blocked"));
        expectReject({{"steps", QJsonArray{QJsonObject{{"action", "keys"}, {"keys", QJsonArray{"a"}}, {"modifiers", QJsonArray{"ctrl"}}}}}}, QStringLiteral("Unexpected"));

        // Type / verify / wait / scroll / menu rules.
        expectReject({{"steps", QJsonArray{QJsonObject{{"action", "type"}, {"text", "line1\nline2"}, {"submit", true}}}}}, QStringLiteral("submit"));
        expectReject({{"steps", QJsonArray{
            QJsonObject{{"action", "type"}, {"text", "hello"}, {"submit", true}},
            QJsonObject{{"action", "verify"}},
        }}}, QStringLiteral("verify"));
        expectReject({{"steps", QJsonArray{QJsonObject{{"action", "wait"}, {"ms", 10}}}}}, QStringLiteral("wait"));
        expectReject({{"steps", QJsonArray{QJsonObject{{"action", "scroll"}, {"direction", "down"}, {"x", 5}}}}}, QStringLiteral("Unexpected"));
        expectReject({{"steps", QJsonArray{QJsonObject{{"action", "menu"}, {"path", QJsonArray{}}}}}}, QStringLiteral("menu"));

        // Policy gating: supervised mode must be refused.
        QVERIFY(settings.save({{"computerUse", QJsonObject{
            {"enabled", true}, {"autonomy", "supervised"}, {"allowedApps", QJsonArray{"org.example.Notes.desktop"}}, {"allowInteraction", true},
        }}}));
        expectReject({{"steps", QJsonArray{QJsonObject{{"action", "wait"}, {"ms", 50}}}}}, QStringLiteral("Autonomous"));

        // Policy gating: allowInteraction=false must be refused.
        QVERIFY(settings.save({{"computerUse", QJsonObject{
            {"enabled", true}, {"autonomy", "autonomous"}, {"allowInteraction", false},
        }}}));
        expectReject({{"steps", QJsonArray{QJsonObject{{"action", "wait"}, {"ms", 50}}}}}, QStringLiteral("Autonomous"));

        // Policy gating: privateMode=true must be refused.
        QVERIFY(settings.save({
            {"privateMode", true},
            {"computerUse", QJsonObject{{"enabled", true}, {"autonomy", "autonomous"}, {"allowInteraction", true}}},
        }));
        expectReject({{"steps", QJsonArray{QJsonObject{{"action", "wait"}, {"ms", 50}}}}}, QStringLiteral("unavailable"));
    }

    void executesFullAutonomousBatchIncludingSubmitAndFocus() {
        QDir(m_dir.filePath(QStringLiteral("config"))).removeRecursively();
        // Start with win-docs active, pass initial window_id="win-notes" to verify initial focus-on-allowed-id!
        setDesktopState({m_notesWin, m_docsWin}, m_docsWin);
        setWorkerState({
            {"win-notes", QJsonObject{
                {"snapshot", "snap-notes-1"},
                {"text", "Inbox"},
                {"controls", QJsonArray{
                    QJsonObject{{"id", "btn-compose"}, {"name", "Compose · New"}, {"role", "push button"},
                                {"visible", true}, {"enabled", true}, {"actions", QJsonArray{"click"}}},
                    QJsonObject{{"id", "edit-msg"}, {"name", "Message"}, {"role", "entry"},
                                {"visible", true}, {"enabled", true}, {"editable", true}, {"multiline", false},
                                {"empty", true}, {"value", ""}, {"focused", false}},
                    QJsonObject{{"id", "btn-save"}, {"name", "Save"}, {"role", "push button"},
                                {"visible", true}, {"enabled", true}, {"actions", QJsonArray{"click"}}},
                }},
            }},
            {"win-docs", QJsonObject{
                {"snapshot", "snap-docs-1"},
                {"text", "Ready"},
                {"controls", QJsonArray{
                    QJsonObject{{"id", "btn-export"}, {"name", "Export"}, {"role", "push button"},
                                {"visible", true}, {"enabled", true}, {"actions", QJsonArray{"click"}}},
                }},
            }},
        });

        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        ComputerBatch batch(actions);

        QVERIFY(settings.save({
            {"privateMode", false},
            {"computerUse", QJsonObject{{"enabled", true}, {"autonomy", "autonomous"}, {"allowInteraction", true}}},
        }));
        QVERIFY(desktop.configure(true));
        actions.begin(QStringLiteral("compose and switch to docs"));

        const QJsonObject args{
            {"app", "Example Notes"},
            {"snapshot", "snap-notes-1"},
            {"steps", QJsonArray{
                QJsonObject{{"action", "click"}, {"element", 0}},
                QJsonObject{{"action", "click"}, {"query", "Save"}},
                QJsonObject{{"action", "type"}, {"query", "Message"}, {"text", "Hello world"}},
                QJsonObject{{"action", "verify"}},
                QJsonObject{{"action", "type"}, {"query", "Message"}, {"text", "Sent note"}, {"replace", true},
                            {"expected_text", "Hello world"}, {"submit", true}},
                QJsonObject{{"action", "key"}, {"key", "s"}, {"modifiers", QJsonArray{"ctrl"}}},
                QJsonObject{{"action", "keys"}, {"keys", QJsonArray{"down", "return"}}},
                QJsonObject{{"action", "scroll"}, {"direction", "down"}, {"amount", 4}},
                QJsonObject{{"action", "menu"}, {"path", QJsonArray{"File", "Export"}}},
                QJsonObject{{"action", "wait"}, {"ms", 50}},
                QJsonObject{{"action", "verify"}, {"text", "Exported"}},
                QJsonObject{{"action", "focus"}, {"app", "org.example.Docs.desktop"}},
                QJsonObject{{"action", "click"}, {"id", "btn-export"}, {"snapshot", "snap-docs-1"}},
            }},
        };

        const auto res = runBatchSync(batch, args);
        QVERIFY2(!res.contains(QStringLiteral("error")), qPrintable(QJsonDocument(res).toJson(QJsonDocument::Compact)));
        QCOMPARE(res.value(QStringLiteral("ok")).toBool(), true);
        QCOMPARE(res.value(QStringLiteral("status")).toString(), QStringLiteral("completed"));
        // 12 raw steps with 2-key "keys" expanding to 2 -> 14 expanded steps!
        QCOMPARE(res.value(QStringLiteral("completed")).toInt(), 14);
        QCOMPARE(res.value(QStringLiteral("window")).toObject().value(QStringLiteral("window_id")).toString(),
                 QStringLiteral("win-docs"));
        QCOMPARE(res.value(QStringLiteral("verified")).toArray(), QJsonArray({3, 11}));
        QCOMPARE(res.value(QStringLiteral("snapshot")).toString(), QStringLiteral("snap-docs-1"));

        // Verify all primitive calls went through Actions::run -> ActionJob without recursive computer_batch.
        const auto log = workerLog();
        QVERIFY(!log.isEmpty());
        QStringList toolsCalled;
        for (const auto &entry : log) {
            const auto t = entry.value(QStringLiteral("tool")).toString();
            QVERIFY(t != QStringLiteral("computer_batch"));
            toolsCalled.append(t);
        }
        QCOMPARE(toolsCalled.first(), QStringLiteral("computer_focus"));
        QVERIFY(toolsCalled.contains(QStringLiteral("computer_click")));
        QVERIFY(toolsCalled.contains(QStringLiteral("computer_type")));
        QVERIFY(toolsCalled.contains(QStringLiteral("computer_key")));
        QVERIFY(toolsCalled.contains(QStringLiteral("computer_scroll")));
        QVERIFY(toolsCalled.contains(QStringLiteral("computer_menu")));
        QVERIFY(toolsCalled.contains(QStringLiteral("computer_read")));
    }

    void blocksSubmitWhenReadbackDoesNotMatchExactFocusedText() {
        QDir(m_dir.filePath(QStringLiteral("config"))).removeRecursively();
        setDesktopState({m_notesWin}, m_notesWin);
        setWorkerState({
            {"win-notes", QJsonObject{
                {"snapshot", "snap-1"},
                {"text", ""},
                {"controls", QJsonArray{
                    QJsonObject{{"id", "edit-msg"}, {"name", "Message"}, {"role", "entry"},
                                {"visible", true}, {"enabled", true}, {"editable", true}, {"multiline", false},
                                {"empty", true}, {"value", ""}, {"focused", true},
                                {"corrupt_on_type", "Wrong text"}},
                }},
            }},
        });

        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        ComputerBatch batch(actions);

        QVERIFY(settings.save({
            {"privateMode", false},
            {"computerUse", QJsonObject{{"enabled", true}, {"autonomy", "autonomous"}, {"allowInteraction", true}}},
        }));
        QVERIFY(desktop.configure(true));
        actions.begin(QStringLiteral("submit mismatch test"));

        const auto res = runBatchSync(batch, {
            {"window_id", "win-notes"},
            {"steps", QJsonArray{
                QJsonObject{{"action", "type"}, {"query", "Message"}, {"text", "Expected text"}, {"submit", true}},
                QJsonObject{{"action", "key"}, {"key", "tab"}},
            }},
        });

        QCOMPARE(res.value(QStringLiteral("status")).toString(), QStringLiteral("needs_recovery"));
        QCOMPARE(res.value(QStringLiteral("completed")).toInt(), 0);
        QCOMPARE(res.value(QStringLiteral("failed_step")).toInt(), 0);
        QCOMPARE(res.value(QStringLiteral("uncertain")).toBool(), true);
        QVERIFY(res.value(QStringLiteral("step_error")).toString().contains(QStringLiteral("did not press Return")));

        // Verify computer_key was NEVER called!
        for (const auto &entry : workerLog())
            QVERIFY(entry.value(QStringLiteral("tool")).toString() != QStringLiteral("computer_key"));

        // 2. Focus lost after typing -> Return is NEVER pressed.
        setWorkerState({
            {"win-notes", QJsonObject{
                {"snapshot", "snap-blur"},
                {"controls", QJsonArray{
                    QJsonObject{{"id", "edit-msg"}, {"name", "Message"}, {"role", "entry"},
                                {"visible", true}, {"enabled", true}, {"editable", true}, {"multiline", false},
                                {"empty", true}, {"value", ""}, {"focused", true}, {"blur_on_type", true}},
                }},
            }},
        });
        const auto blurRes = runBatchSync(batch, {
            {"window_id", "win-notes"},
            {"steps", QJsonArray{
                QJsonObject{{"action", "type"}, {"query", "Message"}, {"text", "Hello"}, {"submit", true}},
            }},
        });
        QCOMPARE(blurRes.value(QStringLiteral("status")).toString(), QStringLiteral("needs_recovery"));
        QCOMPARE(blurRes.value(QStringLiteral("uncertain")).toBool(), true);
        for (const auto &entry : workerLog())
            QVERIFY(entry.value(QStringLiteral("tool")).toString() != QStringLiteral("computer_key"));

        // 3. Non-editable control targeted by id + snapshot -> refused without computer_type.
        setWorkerState({
            {"win-notes", QJsonObject{
                {"snapshot", "snap-nonedit"},
                {"controls", QJsonArray{
                    QJsonObject{{"id", "btn-only"}, {"name", "Submit"}, {"role", "push button"},
                                {"visible", true}, {"enabled", true}, {"editable", false}, {"actions", QJsonArray{"click"}}},
                    QJsonObject{{"id", "edit-full"}, {"name", "Draft"}, {"role", "entry"},
                                {"visible", true}, {"enabled", true}, {"editable", true}, {"empty", false},
                                {"value", "Existing draft"}, {"focused", true}},
                }},
            }},
        });
        const auto nonEditRes = runBatchSync(batch, {
            {"window_id", "win-notes"},
            {"snapshot", "snap-nonedit"},
            {"steps", QJsonArray{
                QJsonObject{{"action", "type"}, {"id", "btn-only"}, {"text", "Hello"}},
            }},
        });
        QCOMPARE(nonEditRes.value(QStringLiteral("status")).toString(), QStringLiteral("needs_recovery"));
        for (const auto &entry : workerLog())
            QVERIFY(entry.value(QStringLiteral("tool")).toString() != QStringLiteral("computer_type"));

        // 4. submit:true on non-empty field without replace -> refused without typing or Return.
        setWorkerState({
            {"win-notes", QJsonObject{
                {"snapshot", "snap-nonedit"},
                {"controls", QJsonArray{
                    QJsonObject{{"id", "edit-full"}, {"name", "Draft"}, {"role", "entry"},
                                {"visible", true}, {"enabled", true}, {"editable", true}, {"empty", false},
                                {"value", "Existing draft"}, {"focused", true}},
                }},
            }},
        });
        const auto nonEmptySubmitRes = runBatchSync(batch, {
            {"window_id", "win-notes"},
            {"steps", QJsonArray{
                QJsonObject{{"action", "type"}, {"query", "Draft"}, {"text", "New text"}, {"submit", true}},
            }},
        });
        QCOMPARE(nonEmptySubmitRes.value(QStringLiteral("status")).toString(), QStringLiteral("needs_recovery"));
        for (const auto &entry : workerLog()) {
            const auto tool = entry.value(QStringLiteral("tool")).toString();
            QVERIFY(tool != QStringLiteral("computer_type") && tool != QStringLiteral("computer_key"));
        }
    }

    void verifiesOnlyTheTypedField_data() {
        QTest::addColumn<bool>("longPage");
        QTest::newRow("another field shows the expected message") << false;
        QTest::newRow("the intended editor is below the unfiltered limit") << true;
    }

    void verifiesOnlyTheTypedField() {
        QFETCH(bool, longPage);
        QDir(m_dir.filePath("config")).removeRecursively();
        setDesktopState({m_notesWin}, m_notesWin);
        QJsonArray controls;
        if (longPage) {
            for (int i = 0; i < 300; ++i)
                controls.append(QJsonObject{{"role", "label"}, {"name", QString::number(i)}, {"visible", true}});
        } else {
            controls.append(QJsonObject{{"id", "other"}, {"role", "entry"}, {"name", "Message"},
                                        {"visible", true}, {"value", "Expected text"}});
        }
        QJsonObject editor{{"id", "draft"}, {"role", "entry"}, {"name", "Message"}, {"focused", true},
                           {"visible", true}, {"enabled", true}, {"editable", true}, {"empty", true}, {"value", ""}};
        if (!longPage)
            editor.insert("corrupt_on_type", "Wrong text");
        controls.append(editor);
        setWorkerState({{"win-notes", QJsonObject{{"controls", controls}}}});
        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        ComputerBatch batch(actions);
        QVERIFY(settings.save({{"computerUse", QJsonObject{{"enabled", true}, {"autonomy", "autonomous"},
                                                            {"allowInteraction", true}}}}));
        QVERIFY(desktop.configure(true));
        actions.begin("verify message");
        const auto result = runBatchSync(batch, {
            {"window_id", "win-notes"},
            {"steps", QJsonArray{
                QJsonObject{{"action", "type"}, {"query", "Message"}, {"text", "Expected text"}},
                QJsonObject{{"action", "verify"}, {"query", "Message"}, {"text", "Expected text"}},
                QJsonObject{{"action", "key"}, {"key", "tab"}},
            }},
        });
        QCOMPARE(result.value("completed").toInt(), longPage ? 3 : 1);
        QCOMPARE(result.value("status").toString(), longPage ? "completed" : "needs_recovery");
        if (!longPage)
            for (const auto &entry : workerLog())
                QVERIFY(entry.value("tool").toString() != "computer_key");
    }

    void suggestionsAreReturnedAndTypedTextProvesNothingAfterReturn() {
        QDir(m_dir.filePath("config")).removeRecursively();
        const QJsonObject field{{"id", "to"}, {"role", "combo box"}, {"name", "Where to?"}, {"focused", true}, {"visible", true},
                                {"enabled", true}, {"editable", true}, {"empty", true}, {"value", ""}, {"expanded", false}};
        auto filled = field;
        filled.insert("value", "Lisbon");
        filled.insert("empty", false);
        const auto reset = [&] {
            setDesktopState({m_notesWin}, m_notesWin);
            setWorkerState({{"win-notes", QJsonObject{
                {"controls", QJsonArray{field}},
                {"arriving", QJsonArray{QJsonObject{{"id", "pt"}, {"role", "list item"}, {"name", "Lisbon, Portugal"}, {"visible", true}}}},
                {"return_opens", QJsonObject{{"title", "Florianópolis to Lisbon"}, {"controls", QJsonArray{filled}}, {"text", "Lisbon\nFLN–PWM"}}},
            }}});
        };
        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        ComputerBatch batch(actions);
        QVERIFY(settings.save({{"computerUse", QJsonObject{{"enabled", true}, {"autonomy", "autonomous"}, {"allowInteraction", true}}}}));
        QVERIFY(desktop.configure(true));
        actions.begin("find flights");
        const QJsonObject type{{"action", "type"}, {"query", "Where to?"}, {"text", "Lisbon"}};
        const auto run = [&](const QJsonArray &steps) {
            return runBatchSync(batch, {{"window_id", "win-notes"}, {"steps", steps}});
        };

        reset();
        const auto typed = run({type, QJsonObject{{"action", "verify"}, {"text", "Lisbon"}}});
        QCOMPARE(typed.value("verified").toArray(), QJsonArray{1});
        QVERIFY(QJsonDocument(typed).toJson().contains("Lisbon, Portugal"));
        QVERIFY(typed.contains("hint"));

        reset();
        const auto found = run({type, type, QJsonObject{{"action", "key"}, {"key", "return"}}, QJsonObject{{"action", "wait"}, {"ms", 50}},
                                QJsonObject{{"action", "verify"}, {"text", "FLN–PWM"}}});
        QCOMPARE(found.value("completed").toInt(), 5);
        QCOMPARE(found.value("window").toObject().value("title").toString(), "Florianópolis to Lisbon");
        QVERIFY(found.value("hint").toString().contains("Another page opened"));
        int typings = 0;
        for (const auto &entry : workerLog())
            typings += entry.value("tool") == "computer_type";
        QCOMPARE(typings, 1);

        reset();
        const auto echoed = run({type, QJsonObject{{"action", "key"}, {"key", "return"}}, QJsonObject{{"action", "verify"}, {"text", "Lisbon"}}});
        QVERIFY(!echoed.contains("verified") && echoed.contains("verification_warning"));
        QVERIFY(echoed.value("text").toString().contains("FLN–PWM"));
        const auto later = run({QJsonObject{{"action", "verify"}, {"text", "Lisbon"}}, QJsonObject{{"action", "key"}, {"key", "tab"}}});
        QCOMPARE(later.value("status").toString(), "needs_recovery");
        QCOMPARE(later.value("completed").toInt(), 0);
        const auto shown = run({QJsonObject{{"action", "key"}, {"key", "tab"}}, QJsonObject{{"action", "verify"}}});
        QCOMPARE(shown.value("completed").toInt(), 1);
        QVERIFY(!shown.contains("verified") && shown.contains("text"));
    }

    void preservesPartialOutcomesOnStaleSnapshotAndMidBatchWindowDrift() {
        QDir(m_dir.filePath(QStringLiteral("config"))).removeRecursively();
        setDesktopState({m_notesWin, m_docsWin}, m_notesWin);
        setWorkerState({
            {"win-notes", QJsonObject{
                {"snapshot", "snap-1"},
                {"text", ""},
                {"controls", QJsonArray{
                    QJsonObject{{"id", "btn-1"}, {"name", "First"}, {"role", "push button"},
                                {"visible", true}, {"enabled", true}, {"actions", QJsonArray{"click"}},
                                {"click_changes_snapshot", true}},
                    QJsonObject{{"id", "btn-2"}, {"name", "Second"}, {"role", "push button"},
                                {"visible", true}, {"enabled", true}, {"actions", QJsonArray{"click"}}},
                }},
            }},
        });

        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        ComputerBatch batch(actions);

        QVERIFY(settings.save({
            {"privateMode", false},
            {"computerUse", QJsonObject{{"enabled", true}, {"autonomy", "autonomous"}, {"allowInteraction", true}}},
        }));
        QVERIFY(desktop.configure(true));
        actions.begin(QStringLiteral("stale snapshot test"));

        // 1. Step 0 mutates snapshot; Step 1 references old snapshot -> needs_recovery with completed=1.
        const auto staleRes = runBatchSync(batch, {
            {"window_id", "win-notes"},
            {"snapshot", "snap-1"},
            {"steps", QJsonArray{
                QJsonObject{{"action", "click"}, {"id", "btn-1"}},
                QJsonObject{{"action", "click"}, {"id", "btn-2"}},
                QJsonObject{{"action", "key"}, {"key", "tab"}},
            }},
        });
        QCOMPARE(staleRes.value(QStringLiteral("status")).toString(), QStringLiteral("needs_recovery"));
        QCOMPARE(staleRes.value(QStringLiteral("completed")).toInt(), 1);
        QCOMPARE(staleRes.value(QStringLiteral("failed_step")).toInt(), 1);
        QCOMPARE(staleRes.value(QStringLiteral("outcomes")).toArray().size(), 1);
        QCOMPARE(staleRes.value(QStringLiteral("snapshot")).toString(), QStringLiteral("snap-1-clicked"));

        // 2. Step 0 causes active window to switch to win-docs unexpectedly -> hard error before Step 1.
        setDesktopState({m_notesWin, m_docsWin}, m_notesWin);
        setWorkerState({
            {"win-notes", QJsonObject{
                {"snapshot", "snap-2"},
                {"controls", QJsonArray{
                    QJsonObject{{"id", "btn-steal"}, {"name", "Open Other"}, {"role", "push button"},
                                {"visible", true}, {"enabled", true}, {"actions", QJsonArray{"click"}},
                                {"click_switches_active_to", "win-docs"}},
                }},
            }},
        });

        const auto driftRes = runBatchSync(batch, {
            {"window_id", "win-notes"},
            {"steps", QJsonArray{
                QJsonObject{{"action", "click"}, {"query", "Open Other"}},
                QJsonObject{{"action", "key"}, {"key", "a"}},
            }},
        });
        QVERIFY(driftRes.contains(QStringLiteral("error")));
        QCOMPARE(driftRes.value(QStringLiteral("completed")).toInt(), 1);
        QCOMPARE(driftRes.value(QStringLiteral("failed_step")).toInt(), 1);
        QVERIFY(driftRes.value(QStringLiteral("error")).toString().contains(QStringLiteral("Completed 1 of 2")));
        for (const auto &entry : workerLog())
            QVERIFY(entry.value(QStringLiteral("tool")).toString() != QStringLiteral("computer_key"));

        // 3. Failed verify stops before subsequent focus step (computer_focus never called).
        setDesktopState({m_notesWin, m_docsWin}, m_notesWin);
        setWorkerState({
            {"win-notes", QJsonObject{
                {"snapshot", "snap-v"},
                {"text", "Actual"},
                {"controls", QJsonArray{
                    QJsonObject{{"id", "btn-go"}, {"name", "Go"}, {"role", "push button"},
                                {"visible", true}, {"enabled", true}, {"actions", QJsonArray{"click"}}},
                }},
            }},
        });
        const auto verifyFailRes = runBatchSync(batch, {
            {"window_id", "win-notes"},
            {"steps", QJsonArray{
                QJsonObject{{"action", "click"}, {"query", "Go"}},
                QJsonObject{{"action", "verify"}, {"text", "Never Appears"}},
                QJsonObject{{"action", "focus"}, {"window_id", "win-docs"}},
            }},
        });
        QCOMPARE(verifyFailRes.value(QStringLiteral("status")).toString(), QStringLiteral("needs_recovery"));
        QCOMPARE(verifyFailRes.value(QStringLiteral("completed")).toInt(), 1);
        QCOMPARE(verifyFailRes.value(QStringLiteral("failed_step")).toInt(), 1);
        for (const auto &entry : workerLog())
            QVERIFY(entry.value(QStringLiteral("tool")).toString() != QStringLiteral("computer_focus"));

        // 4. Mid-batch privateMode toggle stops before next step with partial outcome preserved.
        setDesktopState({m_notesWin}, m_notesWin);
        setWorkerState({
            {"win-notes", QJsonObject{
                {"snapshot", "snap-p"},
                {"controls", QJsonArray{
                    QJsonObject{{"id", "btn-go"}, {"name", "Go"}, {"role", "push button"},
                                {"visible", true}, {"enabled", true}, {"actions", QJsonArray{"click"}}},
                }},
            }},
        });
        QJsonObject privRes;
        QEventLoop privLoop;
        bool madePrivate = false;
        connect(&actions, &Actions::changed, &privLoop, [&] {
            if (!madePrivate && privRes.isEmpty() && actions.driving() && !actions.busy()) {
                madePrivate = true;
                QVERIFY(settings.save({{"privateMode", true}}));
            }
        });
        batch.run({
            {"window_id", "win-notes"},
            {"steps", QJsonArray{
                QJsonObject{{"action", "click"}, {"query", "Go"}},
                QJsonObject{{"action", "wait"}, {"ms", 120}},
                QJsonObject{{"action", "key"}, {"key", "a"}},
            }},
        }, [&](QJsonObject reply) {
            privRes = std::move(reply);
            privLoop.quit();
        });
        if (privRes.isEmpty())
            privLoop.exec();
        QVERIFY(madePrivate);
        QVERIFY(privRes.contains(QStringLiteral("error")));
        QCOMPARE(privRes.value(QStringLiteral("completed")).toInt(), 1);
        QCOMPARE(privRes.value(QStringLiteral("failed_step")).toInt(), 1);
        for (const auto &entry : workerLog())
            QVERIFY(entry.value(QStringLiteral("tool")).toString() != QStringLiteral("computer_key"));
    }

    void preservesSystemSettingsApprovalPromptDeclineAndApprove() {
        QDir(m_dir.filePath(QStringLiteral("config"))).removeRecursively();
        setDesktopState({m_settingsWin}, m_settingsWin);
        setWorkerState({
            {"win-settings", QJsonObject{
                {"snapshot", "snap-sys"},
                {"controls", QJsonArray{
                    QJsonObject{{"id", "btn-dark"}, {"name", "Dark Mode"}, {"role", "push button"},
                                {"visible", true}, {"enabled", true}, {"actions", QJsonArray{"click"}}},
                }},
            }},
        });

        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        ComputerBatch batch(actions);

        QVERIFY(settings.save({
            {"privateMode", false},
            {"computerUse", QJsonObject{{"enabled", true}, {"autonomy", "autonomous"}, {"allowInteraction", true}}},
        }));
        QVERIFY(desktop.configure(true));
        actions.begin(QStringLiteral("change system theme"));

        // 1. Decline System Settings approval -> stops without clicking.
        QJsonObject declinedReply;
        QEventLoop declineLoop;
        QSignalSpy prompted(&actions, &Actions::prompted);
        batch.run({
            {"window_id", "win-settings"},
            {"steps", QJsonArray{
                QJsonObject{{"action", "click"}, {"query", "Dark Mode"}},
                QJsonObject{{"action", "key"}, {"key", "return"}},
            }},
        }, [&](QJsonObject reply) {
            declinedReply = std::move(reply);
            declineLoop.quit();
        });
        QVERIFY(prompted.wait(3000));
        QVERIFY(actions.pending());
        QVERIFY(actions.question().contains(QStringLiteral("system settings"), Qt::CaseInsensitive));
        actions.decline();
        if (declinedReply.isEmpty())
            declineLoop.exec();
        QVERIFY(declinedReply.value(QStringLiteral("error")).toString().contains(QStringLiteral("declined"), Qt::CaseInsensitive));
        QCOMPARE(declinedReply.value(QStringLiteral("completed")).toInt(), 0);
        for (const auto &entry : workerLog())
            QVERIFY(entry.value(QStringLiteral("tool")).toString() != QStringLiteral("computer_click"));

        // 2. Approve System Settings once -> click AND follow-up key run without re-prompting.
        setWorkerState({
            {"win-settings", QJsonObject{
                {"snapshot", "snap-sys"},
                {"controls", QJsonArray{
                    QJsonObject{{"id", "btn-dark"}, {"name", "Dark Mode"}, {"role", "push button"},
                                {"visible", true}, {"enabled", true}, {"actions", QJsonArray{"click"}}},
                }},
            }},
        });
        QJsonObject approvedReply;
        QEventLoop approveLoop;
        prompted.clear();
        batch.run({
            {"window_id", "win-settings"},
            {"steps", QJsonArray{
                QJsonObject{{"action", "click"}, {"query", "Dark Mode"}},
                QJsonObject{{"action", "key"}, {"key", "return"}},
            }},
        }, [&](QJsonObject reply) {
            approvedReply = std::move(reply);
            approveLoop.quit();
        });
        QVERIFY(prompted.wait(3000));
        QCOMPARE(prompted.count(), 1);
        actions.approve();
        if (approvedReply.isEmpty())
            approveLoop.exec();
        QVERIFY2(!approvedReply.contains(QStringLiteral("error")),
                 qPrintable(QJsonDocument(approvedReply).toJson(QJsonDocument::Compact)));
        QCOMPARE(approvedReply.value(QStringLiteral("completed")).toInt(), 2);
        QCOMPARE(prompted.count(), 1);
    }

    void approvingLaunchPreservesVerifiedLauncher() {
        QDir(m_dir.filePath("config")).removeRecursively();
        setDesktopState({m_notesWin}, m_notesWin);
        setWorkerState({});
        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        const QJsonObject policy{{"enabled", true}, {"autonomy", "supervised"}, {"allowInteraction", true},
                                 {"allowedApps", QJsonArray{"org.example.Docs.desktop"}}};
        QVERIFY(settings.save({{"computerUse", policy}}));
        QVERIFY(desktop.configure(true));
        const QJsonObject args{{"app", "Example Docs"}};
        const auto approved = AppFocus::resolve(actions.policy(), args);
        QVERIFY2(approved.contains("desktopFile"), qPrintable(approved["error"].toString()));
        actions.begin("Open Example Docs");
        QEventLoop done;
        actions.run("computer_focus", args, [&](const QJsonObject &) { done.quit(); });
        QVERIFY(actions.pending());
        QVERIFY(workerLog().isEmpty());
        actions.approve();
        if (actions.busy())
            done.exec();
        const auto log = workerLog();
        QCOMPARE(log.size(), 1);
        QCOMPARE(log.first().value("window").toObject(), approved);
    }

    void theAssistantFinishesWhatAQuickStepCouldNotUnlessItIsOff() {
        QDir(m_dir.filePath("config")).removeRecursively();
        setDesktopState({m_notesWin}, m_notesWin);
        setWorkerState({{"win-notes", QJsonObject{{"snapshot", "snap-1"}, {"controls", QJsonArray{}}}}});
        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        Router router(settings);
        LocalTask task(actions, router);
        QVERIFY(desktop.configure(true));
        QSignalSpy finished(&task, &LocalTask::finished);
        for (const auto &[autonomy, handoff] : {std::pair{"autonomous", "Click Save"}, std::pair{"supervised", ""}}) {
            QVERIFY(settings.save({{"computerUse", QJsonObject{{"enabled", true}, {"autonomy", autonomy}, {"allowInteraction", true},
                                                               {"allowedApps", QJsonArray{m_notesWin["desktopId"].toString("org.example.Notes.desktop")}}}}}));
            task.start("Click Save", {{"action", "click_control"}, {"target", "Save"}});
            QVERIFY(!finished.isEmpty() || finished.wait(5000));
            const auto result = finished.takeFirst();
            QVERIFY(!result.at(1).toString().isEmpty());
            QCOMPARE(result.at(2).toString(), QString(handoff));
        }
    }

    void pausesForTheUserAndStopsOnCancelWithoutAffectingIdleActions() {
        QDir(m_dir.filePath(QStringLiteral("config"))).removeRecursively();
        setDesktopState({m_notesWin}, m_notesWin);
        setWorkerState({
            {"win-notes", QJsonObject{
                {"snapshot", "snap-1"},
                {"controls", QJsonArray{
                    QJsonObject{{"id", "btn-ok"}, {"name", "OK"}, {"role", "push button"},
                                {"visible", true}, {"enabled", true}, {"actions", QJsonArray{"click"}}},
                }},
            }},
        });

        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        ComputerBatch batch(actions);

        QVERIFY(settings.save({
            {"privateMode", false},
            {"computerUse", QJsonObject{{"enabled", true}, {"autonomy", "autonomous"}, {"allowInteraction", true}}},
        }));
        QVERIFY(desktop.configure(true));
        for (const int completed : {0, 1}) {
            actions.begin("takeover test");
            m_wayland.settle();
            QJsonArray steps;
            if (completed)
                steps.append(QJsonObject{{"action", "click"}, {"query", "OK"}});
            steps.append(QJsonObject{{"action", "wait"}, {"ms", 1500}});
            steps.append(QJsonObject{{"action", "key"}, {"key", "a"}});

            QJsonObject takeoverReply;
            int replyCount = 0;
            QEventLoop takeoverLoop;
            bool interrupted = false;
            connect(&actions, &Actions::changed, &takeoverLoop, [&] {
                if (!replyCount && !interrupted && actions.driving() && !actions.busy())
                    interrupted = m_wayland.triggerTakeover();
            });
            batch.run({{"window_id", "win-notes"}, {"steps", steps}}, [&](QJsonObject reply) {
                takeoverReply = std::move(reply);
                ++replyCount;
                takeoverLoop.quit();
            });
            if (!replyCount)
                takeoverLoop.exec();
            QCOMPARE(replyCount, 1);
            for (const auto &entry : workerLog())
                QVERIFY(entry.value("tool") != "computer_key");
            QVERIFY(interrupted);
            QVERIFY(takeoverReply["error"].toString().contains("still stands"));
            QVERIFY(!takeoverReply.contains("cancelled"));
            QCOMPARE(takeoverReply.value("completed").toInt(), completed);

            // The same request goes on once their hands are still.
            QJsonObject resumed;
            QEventLoop resumeLoop;
            batch.run({{"window_id", "win-notes"}, {"steps", QJsonArray{QJsonObject{{"action", "wait"}, {"ms", 50}}}}}, [&](QJsonObject reply) {
                resumed = std::move(reply);
                resumeLoop.quit();
            });
            QVERIFY2(resumed.isEmpty(), QJsonDocument(resumed).toJson().constData());
            QVERIFY(actions.waiting());
            m_wayland.settle();
            resumeLoop.exec();
            QCOMPARE(resumed["completed"].toInt(), 1);
        }

        // Movement before an action waits for the user's hands to settle instead of stopping the request.
        {
            actions.begin("settle test");
            QSignalSpy stopped(&actions, &Actions::takeover);
            QVERIFY(m_wayland.triggerTakeover());
            QJsonObject settled;
            QEventLoop loop;
            batch.run({{"window_id", "win-notes"}, {"steps", QJsonArray{QJsonObject{{"action", "wait"}, {"ms", 50}}}}},
                      [&](QJsonObject reply) {
                settled = std::move(reply);
                loop.quit();
            });
            QVERIFY2(settled.isEmpty(), QJsonDocument(settled).toJson().constData());
            QVERIFY(actions.waiting());
            m_wayland.settle();
            loop.exec();
            QCOMPARE(settled.value("completed").toInt(), 1);
            QVERIFY(!settled.contains("error"));
            QVERIFY(stopped.isEmpty());
        }

        // 2. Explicit cancel() during wait replies once and does not run later steps.
        setWorkerState({
            {"win-notes", QJsonObject{{"snapshot", "snap-1"}, {"controls", QJsonArray{}}}},
        });
        actions.begin(QStringLiteral("cancel test"));
        QJsonObject cancelReply;
        int cancelCount = 0;
        batch.run({
            {"window_id", "win-notes"},
            {"steps", QJsonArray{
                QJsonObject{{"action", "wait"}, {"ms", 1500}},
                QJsonObject{{"action", "key"}, {"key", "b"}},
            }},
        }, [&](QJsonObject reply) {
            cancelReply = std::move(reply);
            ++cancelCount;
        });
        // Concurrent run() while active must be rejected without cancelling the active batch.
        QJsonObject busyReply;
        batch.run({
            {"window_id", "win-notes"},
            {"steps", QJsonArray{QJsonObject{{"action", "wait"}, {"ms", 50}}}},
        }, [&](QJsonObject reply) { busyReply = std::move(reply); });
        QVERIFY(busyReply.value(QStringLiteral("error")).toString().contains(QStringLiteral("Wait for the previous action")));
        QCOMPARE(cancelCount, 0);

        batch.cancel();
        QCOMPARE(cancelCount, 1);
        QVERIFY(cancelReply.contains(QStringLiteral("error")));
        QCOMPARE(cancelReply.value(QStringLiteral("cancelled")).toBool(), true);
        QVERIFY(workerLog().isEmpty());

        // 3. Calling cancel() while idle must NOT disturb an unrelated active Actions call.
        actions.begin(QStringLiteral("unrelated ask"));
        QJsonObject askReply;
        actions.run(QStringLiteral("ask_user"), {{QStringLiteral("question"), QStringLiteral("Continue?")}},
                    [&](const QJsonObject &r) { askReply = r; });
        QVERIFY(actions.pending());
        batch.cancel();
        QVERIFY(actions.pending());
        QVERIFY(askReply.isEmpty());
        actions.cancel();
    }
};

int main(int argc, char **argv) {
    if (argc > 2 && QString::fromLatin1(argv[1]) == QStringLiteral("--action-worker"))
        return runTestWorker(atoi(argv[2]));
    QCoreApplication app(argc, argv);
    ComputerBatchTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "computerbatch_test.moc"
