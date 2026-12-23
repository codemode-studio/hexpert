// Adapted from Omacut, Copyright (c) 2026 David Heinemeier Hansson, MIT (see Omarchy-LICENSE).
#include "portalfilepicker.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDir>
#include <QUuid>

namespace {
const auto service = QStringLiteral("org.freedesktop.portal.Desktop");
const auto request = QStringLiteral("org.freedesktop.portal.Request");
}

PortalFilePicker::~PortalFilePicker() {
    cancel();
}

void PortalFilePicker::open(bool folder) {
    cancel();
    auto bus = QDBusConnection::sessionBus();
    const auto token = "hexpert_" + QUuid::createUuid().toString(QUuid::Id128);
    const auto sender = bus.baseService().mid(1).replace('.', '_');
    // The portal can send Response before the OpenFile reply arrives.
    if (!bus.isConnected() || !subscribe("/org/freedesktop/portal/desktop/request/" + sender + '/' + token)) {
        clear();
        emit failed();
        return;
    }
    const QVariantMap options{{"handle_token", token}, {"modal", true}, {"multiple", !folder}, {"directory", folder},
                              {"current_folder", QDir::homePath().toUtf8() + '\0'}, {"accept_label", tr("Add")}};
    auto call = QDBusMessage::createMethodCall(service, "/org/freedesktop/portal/desktop",
                                               "org.freedesktop.portal.FileChooser", "OpenFile");
    call << QString{} << ("Hexpert — " + (folder ? tr("Add Folder") : tr("Add Files"))) << options;
    m_watcher = new QDBusPendingCallWatcher(bus.asyncCall(call, 5000), this);
    connect(m_watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *watcher) {
        if (watcher != m_watcher)
            return;
        QDBusPendingReply<QDBusObjectPath> reply = *watcher;
        const auto path = reply.isError() ? QString{} : reply.value().path();
        if (path == m_path)
            return;
        clear();
        if (path.isEmpty() || !subscribe(path)) {
            clear();
            emit failed();
        }
    });
}

bool PortalFilePicker::subscribe(const QString &path) {
    m_path = path;
    return QDBusConnection::sessionBus().connect(service, path, request, "Response",
        this, SLOT(received(uint,QVariantMap,QDBusMessage)));
}

void PortalFilePicker::received(uint status, const QVariantMap &results, const QDBusMessage &message) {
    if (message.path() != m_path)
        return;
    clear();
    if (status == 1)
        return;
    QList<QUrl> urls;
    for (const auto &uri : results.value("uris").toStringList())
        urls.append(QUrl(uri));
    if (status || urls.isEmpty())
        emit failed();
    else
        emit selected(urls);
}

void PortalFilePicker::clear() {
    if (m_watcher) {
        m_watcher->deleteLater();
        m_watcher = nullptr;
    }
    if (!m_path.isEmpty()) {
        QDBusConnection::sessionBus().disconnect(service, m_path, request, "Response",
            this, SLOT(received(uint,QVariantMap,QDBusMessage)));
        m_path.clear();
    }
}

void PortalFilePicker::cancel() {
    if (!m_path.isEmpty())
        QDBusConnection::sessionBus().send(QDBusMessage::createMethodCall(service, m_path, request, "Close"));
    clear();
}
