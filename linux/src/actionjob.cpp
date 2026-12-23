#include "actionjob.h"
#include "computeruse.h"
#include "integrations.h"
#include "settings.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonDocument>
#include <csignal>
#include <sys/prctl.h>
#include <unistd.h>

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
    m_process->setChildProcessModifier([] {
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) == -1 || getppid() == 1)
            _exit(126);
    });
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError reason) {
        if (reason == QProcess::FailedToStart)
            emit finished({{"error", tr("Could not start the action.")}});
    });
    connect(m_process, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        m_timer.stop();
        const auto reply = QJsonDocument::fromJson(m_process->readAllStandardOutput()).object();
        if (code || status != QProcess::NormalExit || reply.isEmpty())
            emit finished({{"error", tr("The action stopped. Check what changed before trying again.")}});
        else
            emit finished(reply);
    });
    m_timer.start(timeoutMs);
    m_process->start(QCoreApplication::applicationFilePath(), {"--action-worker"});
    m_process->write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    m_process->closeWriteChannel();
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

int ActionJob::worker() {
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
    else if (!settings.saveFailed() && tool.startsWith("computer_"))
        reply = ComputerUse::perform(settings.section("computerUse"), request["window"].toObject(), tool, arguments);
    else if (settings.saveFailed() || !Integrations::tools(settings.section("macIntegrations")).contains(tool))
        reply = {{"error", "This action is unavailable."}};
    else if (tool == "run_shortcut")
        reply = Integrations::runShortcut(arguments["name"].toString(), arguments["digest"].toString());
    else
        reply = Integrations::perform(tool, arguments);
    std::puts(QJsonDocument(reply).toJson(QJsonDocument::Compact).constData());
    return 0;
}
