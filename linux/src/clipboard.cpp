#include "clipboard.h"
#include "ext-data-control-v1-client-protocol.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QList>
#include <QThread>
#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <wayland-client.h>

namespace {
constexpr qsizetype largestClipboard = 64 * 1024 * 1024;
constexpr auto sensitiveHint = "x-kde-passwordManagerHint";

struct Entry {
    QByteArray type;
    QByteArray data;
};

struct Offer {
    ext_data_control_offer_v1 *handle = nullptr;
    QList<QByteArray> types;
};

struct Clipboard {
    wl_display *display = nullptr;
    wl_seat *seat = nullptr;
    ext_data_control_manager_v1 *manager = nullptr;
    ext_data_control_device_v1 *device = nullptr;
    ext_data_control_source_v1 *source = nullptr;
    Offer *pending = nullptr;
    Offer *current = nullptr;
    QList<Entry> served;
    bool owned = false;
    bool lending = false;
    bool lost = false;
};

void release(Offer *offer) {
    if (offer) {
        ext_data_control_offer_v1_destroy(offer->handle);
        delete offer;
    }
}

bool writeAll(int fd, const QByteArray &data) {
    fcntl(fd, F_SETFL, O_NONBLOCK);
    const QDeadlineTimer deadline(3000);
    for (qsizetype at = 0; at < data.size();) {
        pollfd ready{fd, POLLOUT, 0};
        if (poll(&ready, 1, std::max<int>(0, deadline.remainingTime())) <= 0)
            return false;
        const auto n = ::write(fd, data.constData() + at, size_t(data.size() - at));
        if (n <= 0)
            return false;
        at += n;
    }
    return true;
}

const wl_registry_listener globals{
    [](void *data, wl_registry *registry, uint32_t name, const char *type, uint32_t) {
        auto &self = *static_cast<Clipboard *>(data);
        if (!std::strcmp(type, wl_seat_interface.name) && !self.seat)
            self.seat = static_cast<wl_seat *>(wl_registry_bind(registry, name, &wl_seat_interface, 1));
        else if (!std::strcmp(type, ext_data_control_manager_v1_interface.name))
            self.manager = static_cast<ext_data_control_manager_v1 *>(
                wl_registry_bind(registry, name, &ext_data_control_manager_v1_interface, 1));
    },
    [](void *, wl_registry *, uint32_t) {}
};

const ext_data_control_offer_v1_listener offered{
    [](void *data, ext_data_control_offer_v1 *, const char *type) { static_cast<Offer *>(data)->types.append(type); }
};

const ext_data_control_device_v1_listener selections{
    [](void *data, ext_data_control_device_v1 *, ext_data_control_offer_v1 *handle) {
        auto &self = *static_cast<Clipboard *>(data);
        release(self.pending);
        self.pending = new Offer{handle, {}};
        ext_data_control_offer_v1_add_listener(handle, &offered, self.pending);
    },
    [](void *data, ext_data_control_device_v1 *, ext_data_control_offer_v1 *handle) {
        auto &self = *static_cast<Clipboard *>(data);
        release(self.current);
        self.current = handle ? std::exchange(self.pending, nullptr) : nullptr;
    },
    [](void *data, ext_data_control_device_v1 *) { static_cast<Clipboard *>(data)->lost = true; },
    [](void *data, ext_data_control_device_v1 *, ext_data_control_offer_v1 *handle) {
        auto &self = *static_cast<Clipboard *>(data);
        if (handle)
            release(std::exchange(self.pending, nullptr));
    }
};

const ext_data_control_source_v1_listener requests{
    [](void *data, ext_data_control_source_v1 *, const char *type, int32_t fd) {
        const auto &self = *static_cast<Clipboard *>(data);
        bool taken = false;
        for (const auto &entry : self.served)
            if (entry.type == type) {
                taken = writeAll(fd, entry.data) && self.lending && entry.type != sensitiveHint;
                break;
            }
        ::close(fd);
        if (taken) {
            std::puts("taken");
            std::fflush(stdout);
        }
    },
    [](void *data, ext_data_control_source_v1 *source) {
        auto &self = *static_cast<Clipboard *>(data);
        ext_data_control_source_v1_destroy(source);
        if (self.source == source) {
            self.source = nullptr;
            self.owned = false;
        }
    }
};

void offer(Clipboard &board, QList<Entry> entries) {
    auto *previous = std::exchange(board.source, nullptr);
    board.served = std::move(entries);
    board.owned = !board.served.isEmpty();
    if (board.owned) {
        board.source = ext_data_control_manager_v1_create_data_source(board.manager);
        ext_data_control_source_v1_add_listener(board.source, &requests, &board);
        for (const auto &entry : std::as_const(board.served))
            ext_data_control_source_v1_offer(board.source, entry.type.constData());
    }
    ext_data_control_device_v1_set_selection(board.device, board.source);
    if (previous)
        ext_data_control_source_v1_destroy(previous);
    wl_display_roundtrip(board.display);
}

bool snapshot(Clipboard &board, QList<Entry> &saved) {
    if (!board.current)
        return true;
    const QDeadlineTimer deadline(1500);
    qsizetype total = 0;
    for (const auto &type : std::as_const(board.current->types)) {
        if (std::any_of(saved.begin(), saved.end(), [&](const Entry &entry) { return entry.type == type; }))
            continue;
        int ends[2];
        if (::pipe2(ends, O_CLOEXEC) != 0)
            return false;
        ext_data_control_offer_v1_receive(board.current->handle, type.constData(), ends[1]);
        wl_display_flush(board.display);
        ::close(ends[1]);
        QByteArray data;
        char chunk[65536];
        for (;;) {
            pollfd ready{ends[0], POLLIN, 0};
            const auto n = poll(&ready, 1, std::max<int>(0, deadline.remainingTime())) > 0
                ? ::read(ends[0], chunk, sizeof chunk) : -1;
            if (n < 0 || (total += n) > largestClipboard) {
                ::close(ends[0]);
                return false;
            }
            if (n == 0)
                break;
            data.append(chunk, n);
        }
        ::close(ends[0]);
        saved.append({type, data});
    }
    return true;
}

int report(const char *status) {
    std::puts(status);
    std::fflush(stdout);
    return 1;
}

bool dispatch(Clipboard &board, bool watchInput, bool &inputClosed) {
    while (wl_display_prepare_read(board.display) != 0)
        if (wl_display_dispatch_pending(board.display) < 0)
            return false;
    wl_display_flush(board.display);
    pollfd ready[2]{{wl_display_get_fd(board.display), POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
    poll(ready, watchInput ? 2 : 1, -1);
    if (ready[0].revents) {
        if (wl_display_read_events(board.display) < 0)
            return false;
    } else {
        wl_display_cancel_read(board.display);
    }
    char ignored[64];
    if (watchInput && ready[1].revents && ::read(STDIN_FILENO, ignored, sizeof ignored) <= 0)
        inputClosed = true;
    return wl_display_dispatch_pending(board.display) >= 0 && !board.lost;
}
}

ClipboardLoan::~ClipboardLoan() {
    if (m_helper.state() == QProcess::NotRunning)
        return;
    m_helper.closeWriteChannel();
    m_helper.waitForFinished(4000);
}

bool ClipboardLoan::take(const QString &text, QString *error) {
    const auto fail = [error](const QString &reason) {
        if (error)
            *error = reason;
        return false;
    };
    const auto utf8 = text.toUtf8();
    m_helper.setStandardErrorFile(QProcess::nullDevice());
    m_helper.start(QCoreApplication::applicationDirPath() + "/hexpert", {"--clipboard-loan"});
    m_helper.write(QByteArray::number(utf8.size()) + '\n' + utf8);
    const QDeadlineTimer deadline(4000);
    while (!m_helper.canReadLine())
        if (!m_helper.waitForReadyRead(std::max<int>(0, deadline.remainingTime())))
            return fail(QStringLiteral("Could not use the clipboard to insert text."));
    const auto status = m_helper.readLine().trimmed();
    if (status == "ready")
        return true;
    return fail(status == "sensitive" ? QStringLiteral("The clipboard holds a password. Clear it, then try again.")
        : status == "unsaved" ? QStringLiteral("Could not keep a copy of the clipboard, so nothing was inserted.")
        : QStringLiteral("Could not use the clipboard to insert text."));
}

bool ClipboardLoan::paste(const std::function<bool()> &press) {
    // Clipboard managers read new text at once, so what's read after the shortcut is the app's doing.
    QThread::msleep(100);
    m_helper.waitForReadyRead(1);
    m_helper.readAll();
    if (!press() || !m_helper.waitForReadyRead(3000))
        return false;
    // Some apps read it a second time.
    QThread::msleep(200);
    return true;
}

int ClipboardLoan::serve() {
    std::signal(SIGPIPE, SIG_IGN);
    QByteArray header;
    char byte;
    while (header.size() < 12 && ::read(STDIN_FILENO, &byte, 1) == 1 && byte != '\n')
        header.append(byte);
    bool valid = false;
    const auto size = header.toLongLong(&valid);
    if (!valid || size <= 0 || size > 1024 * 1024)
        return 1;
    QByteArray text(size, Qt::Uninitialized);
    for (qint64 at = 0; at < size;) {
        const auto n = ::read(STDIN_FILENO, text.data() + at, size_t(size - at));
        if (n <= 0)
            return 1;
        at += n;
    }

    Clipboard board;
    board.display = wl_display_connect(nullptr);
    if (!board.display)
        return report("unavailable");
    auto *registry = wl_display_get_registry(board.display);
    wl_registry_add_listener(registry, &globals, &board);
    if (wl_display_roundtrip(board.display) < 0 || !board.seat || !board.manager)
        return report("unavailable");
    board.device = ext_data_control_manager_v1_get_data_device(board.manager, board.seat);
    ext_data_control_device_v1_add_listener(board.device, &selections, &board);
    if (wl_display_roundtrip(board.display) < 0 || board.lost)
        return report("unavailable");
    if (board.current && board.current->types.contains(sensitiveHint))
        return report("sensitive");
    QList<Entry> saved;
    if (!snapshot(board, saved))
        return report("unsaved");

    offer(board, {{"text/plain;charset=utf-8", text}, {"text/plain", text}, {"UTF8_STRING", text}, {sensitiveHint, "secret"}});
    if (board.lost || !board.owned)
        return report("unavailable");
    board.lending = true;
    report("ready");
    bool returned = false;
    while (!returned && board.owned)
        if (!dispatch(board, true, returned))
            return 1;
    if (!board.owned)
        return 0;
    board.lending = false;
    offer(board, std::move(saved));
    if (!board.owned || ::fork() != 0)
        ::_exit(0);
    ::setsid();
    const int null = ::open("/dev/null", O_RDWR);
    for (const int fd : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO})
        ::dup2(null, fd);
    while (board.owned && dispatch(board, false, returned)) {}
    ::_exit(0);
}
