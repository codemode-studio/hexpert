#include "control.h"

#include <QJsonDocument>
#include <QStandardPaths>
#include <QTimer>
#include <QDeadlineTimer>
#include <sys/stat.h>
#include <unistd.h>

namespace {
QString path() {
    return QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) + "/hexpert.sock";
}

QJsonObject failure(const QString &error) { return {{"error", error}}; }

void send(QLocalSocket *socket, const QJsonObject &reply) {
    socket->write(QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n');
    socket->disconnectFromServer();
}
}

Control::Control(Settings &settings, Meeting &meeting) : m_settings(settings), m_meeting(meeting) {
    connect(&m_server, &QLocalServer::newConnection, this, &Control::accept);
    connect(&m_meeting, &Meeting::capturing, this, [this] {
        if (m_request && m_approved && !stopping())
            finish(History::summary(m_meeting.id()));
    });
    connect(&m_meeting, &Meeting::ended, this, [this] {
        if (!m_request)
            return;
        if (m_approved && m_id == m_meeting.id())
            finish(History::summary(m_id));
        else
            finish(failure(m_meeting.problem().isEmpty() ? "The recording has ended." : m_meeting.problem()));
    });
    connect(&m_settings, &Settings::changed, this, [this] {
        if (pending() && (!m_settings.meetingsEnabled() || m_settings.privateMode()))
            respond(false);
    });
}

bool Control::listen() {
    const auto name = path();
    struct stat info{};
    if (::lstat(QFile::encodeName(name).constData(), &info) == 0) {
        if (!S_ISSOCK(info.st_mode) || info.st_uid != getuid() || !QLocalServer::removeServer(name))
            return false;
    }
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    return m_server.listen(name);
}

QJsonObject Control::call(const QString &method, const QJsonObject &arguments) {
    QLocalSocket socket;
    socket.connectToServer(path());
    if (!socket.waitForConnected(1000))
        return failure("Open Hexpert first.");
    const QJsonObject request{{"method", method}, {"arguments", arguments}};
    socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    if (!socket.waitForBytesWritten(1000))
        return failure("Could not contact Hexpert.");
    const bool approval = method == "record_meeting" || method == "stop_meeting";
    QDeadlineTimer deadline(approval ? 300000 : 3000);
    while (!socket.canReadLine() && !deadline.hasExpired() && socket.bytesAvailable() <= 65536) {
        if (!socket.waitForReadyRead(deadline.remainingTime()))
            break;
    }
    const auto reply = QJsonDocument::fromJson(socket.readLine(65536)).object();
    return reply.isEmpty() ? failure("Hexpert did not respond.") : reply;
}

void Control::accept() {
    while (auto *socket = m_server.nextPendingConnection()) {
        socket->setReadBufferSize(8192);
        connect(socket, &QLocalSocket::disconnected, this, [this, socket] {
            if (socket == m_request)
                finish({});
            socket->deleteLater();
        });
        connect(socket, &QLocalSocket::readyRead, this, [this, socket] { handle(socket); });
        QTimer::singleShot(3000, socket, [this, socket] {
            if (m_request != socket)
                socket->abort();
        });
        if (socket->bytesAvailable())
            handle(socket);
    }
}

void Control::handle(QLocalSocket *socket) {
    if (!socket->canReadLine())
        return;
    disconnect(socket, &QLocalSocket::readyRead, this, nullptr);
    const auto request = QJsonDocument::fromJson(socket->readLine()).object();
    const auto method = request["method"].toString();
    const auto arguments = request["arguments"].toObject();
    const auto id = arguments.value("id").toString();
    const auto title = arguments.value("title").toString().simplified();
    if (method == "settings" || method == "setup" || method == "show" || method == "hide" || method == "toggle") {
        emit activate(method);
        send(socket, {{"ok", true}});
    } else if (!m_settings.meetingsEnabled() || m_settings.privateMode()) {
        send(socket, failure("Meeting access is off in Settings."));
    } else if (method == "meeting_status") {
        const auto state = m_meeting.recording() ? "recording" : m_meeting.finishing() ? "finishing" :
            m_meeting.following() ? "following" : "idle";
        send(socket, {{"state", state}, {"id", m_meeting.active() ? QJsonValue(m_meeting.id()) : QJsonValue::Null},
            {"title", m_meeting.active() ? QJsonValue(m_meeting.title()) : QJsonValue::Null},
            {"issue", m_meeting.problem().isEmpty() ? QJsonValue::Null : QJsonValue(m_meeting.problem())}});
    } else if (m_request) {
        send(socket, failure("Another request is in progress."));
    } else if (method == "stop_meeting" && (!m_meeting.recording()
               || (arguments.contains("id") && m_meeting.id().compare(id, Qt::CaseInsensitive)))) {
        send(socket, failure("No matching recording is running."));
    } else if (method == "record_meeting" && (m_meeting.active() || title.size() > 200)) {
        send(socket, failure("Check the meeting title and recording status."));
    } else if (method == "record_meeting" || method == "stop_meeting") {
        m_request = socket;
        m_approved = false;
        m_id = method == "stop_meeting" ? m_meeting.id() : QString{};
        m_title = stopping() ? m_meeting.title() : title;
        QTimer::singleShot(60000, socket, [this, socket] {
            if (m_request == socket && pending())
                respond(false);
        });
        emit changed();
        emit showRequest();
    } else
        send(socket, failure("Unknown command."));
}

void Control::finish(const QJsonObject &result) {
    auto socket = m_request;
    m_request.clear();
    m_id.clear();
    m_title.clear();
    m_approved = false;
    if (socket && socket->state() == QLocalSocket::ConnectedState)
        send(socket, result);
    emit changed();
}

void Control::respond(bool allow) {
    if (!pending())
        return;
    if (!allow || !m_settings.meetingsEnabled() || m_settings.privateMode()) {
        finish(failure("Recording request declined."));
        return;
    }
    m_approved = true;
    emit changed();
    if (stopping()) {
        if (!m_meeting.recording() || m_meeting.id() != m_id)
            finish(failure("The recording has ended."));
        else
            m_meeting.stop();
    } else if (!m_meeting.start(m_title))
        finish(failure(m_meeting.problem().isEmpty() ? "Could not start recording." : m_meeting.problem()));
}
