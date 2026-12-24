#include "actionjob.h"
#include "computeruse.h"
#include "integrations.h"
#include "settings.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPointer>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <unistd.h>

namespace {
constexpr auto claimed = "pointer claimed\n";
constexpr auto released = "pointer released\n";
constexpr auto taken = "pointer taken\n";
bool isWorker = false;
}

ActionJob::ActionJob(QObject *parent) : QObject(parent) {
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, [this] {
        cancel();
        emit finished({{"error", tr("The action timed out. Check what changed before trying again.")}});
    });
}

ActionJob::~ActionJob() {
    cancel();
}

void ActionJob::start(const QString &name, const QJsonObject &args, const QJsonObject &window, int timeoutMs) {
    cancel();
    const QJsonObject request{{"tool", name}, {"arguments", args}, {"window", window}};
    m_process = new QProcess(this);
    m_process->setStandardErrorFile(QProcess::nullDevice());
    m_result = std::make_unique<QFile>();
    const int result = memfd_create("hexpert-action", MFD_CLOEXEC);
    if (result == -1 || !m_result->open(result, QIODevice::ReadWrite, QFileDevice::AutoCloseHandle)) {
        std::exchange(m_process, nullptr)->deleteLater();
        emit finished({{"error", tr("Could not start the action.")}});
        return;
    }
    m_process->setChildProcessModifier([result] {
        if (fcntl(result, F_SETFD, 0) == -1)
            _exit(126);
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) == -1 || getppid() == 1)
            _exit(126);
    });
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError reason) {
        if (reason == QProcess::FailedToStart)
            emit finished({{"error", tr("Could not start the action.")}});
    });
    m_notices.clear();
    connect(m_process, &QProcess::readyReadStandardOutput, this, &ActionJob::read);
    connect(m_process, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        m_timer.stop();
        const QPointer guard(this);
        read();
        if (!guard || !m_process)
            return;
        const auto reply = QJsonDocument::fromJson(m_result->seek(0) ? m_result->readAll() : QByteArray{}).object();
        if (code || status != QProcess::NormalExit || reply.isEmpty())
            emit finished({{"error", tr("The action stopped. Check what changed before trying again.")}});
        else
            emit finished(reply);
    });
    m_timer.start(timeoutMs);
    m_process->start(QCoreApplication::applicationFilePath(), {"--action-worker", QString::number(result)});
    m_process->write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
}

void ActionJob::cancel() {
    m_timer.stop();
    if (auto *process = std::exchange(m_process, nullptr)) {
        process->disconnect(this);
        if (process->state() != QProcess::NotRunning) {
            process->kill();
            process->waitForFinished(150);
        }
        process->deleteLater();
    }
}

void ActionJob::read() {
    m_notices += m_process->readAllStandardOutput();
    const auto noticed = [this](const QByteArray &notice) {
        const auto at = m_notices.indexOf(notice);
        if (at >= 0)
            m_notices.remove(at, notice.size());
        return at >= 0;
    };
    if (noticed(claimed)) {
        emit ownInput(true);
        m_process->write("\n");
    }
    if (noticed(released))
        emit ownInput(false);
    if (noticed(taken)) {
        emit ownInput(false);
        emit takenOver();
    }
}

// The app must know which pointer movement is Hexpert's own before it happens, or it would stop itself.
bool ActionJob::claimPointer() {
    if (!isWorker)
        return true;
    std::fputs(claimed, stdout);
    std::fflush(stdout);
    pollfd reply{STDIN_FILENO, POLLIN, 0};
    char byte;
    return poll(&reply, 1, 1000) == 1 && ::read(STDIN_FILENO, &byte, 1) == 1;
}

void ActionJob::releasePointer(bool byUser) {
    if (!isWorker)
        return;
    std::fputs(byUser ? taken : released, stdout);
    std::fflush(stdout);
}

OwnInput::OwnInput() : allowed(ActionJob::claimPointer()) {}

OwnInput::~OwnInput() {
    ActionJob::releasePointer(false);
}

int ActionJob::worker(int resultFd) {
    isWorker = true;
    fcntl(resultFd, F_SETFD, FD_CLOEXEC);
    const auto parent = QFileInfo(QString("/proc/%1/exe").arg(getppid())).canonicalFilePath();
    if (parent != QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath())
        return 1;
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly))
        return 1;
    const auto bytes = input.readLine(512 * 1024);
    if (!bytes.endsWith('\n'))
        return 1;
    const auto request = QJsonDocument::fromJson(bytes).object();
    const auto tool = request["tool"].toString();
    const auto arguments = request["arguments"].toObject();
    const Settings settings;
    QJsonObject reply;
    if (settings.privateMode() && ComputerUse::gesture(tool))
        reply = {{"error", "Window gestures are unavailable in Private Mode."}};
    else if (!settings.saveFailed() && tool == "window_content")
        reply = ComputerUse::content(settings.section("computerUse"), request["window"].toObject());
    else if (!settings.saveFailed() && tool.startsWith("computer_")) {
        const auto policy = settings.section("computerUse");
        reply = ComputerUse::perform(policy, request["window"].toObject(), tool, arguments);
        if (!settings.privateMode() && !arguments["text_only"].toBool())
            reply = ComputerUse::withPicture(policy, tool, reply);
    }
    else if (settings.saveFailed() || !Integrations::tools(settings.section("macIntegrations")).contains(tool))
        reply = {{"error", "This action is unavailable."}};
    else if (tool == "run_shortcut")
        reply = Integrations::runShortcut(arguments["name"].toString(), arguments["digest"].toString());
    else
        reply = Integrations::perform(tool, arguments);
    QFile result;
    return result.open(resultFd, QIODevice::WriteOnly) && result.write(QJsonDocument(reply).toJson(QJsonDocument::Compact)) > 0
        && result.flush() ? 0 : 1;
}
