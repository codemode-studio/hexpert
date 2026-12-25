#include "background.h"

#include "computeruse.h"
#include "hiddendesktop.h"
#include "settings.h"
#include "spokenanswer.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>
#include <utility>

Background::Background(Settings &settings) : m_settings(settings) {
    connect(&m_settings, &Settings::changed, this, [this] {
        if (busy() && !allowed())
            stop();
    });
}

Background::~Background() {
    if (m_process) {
        m_process->disconnect(this);
        m_process->closeWriteChannel();
        QProcess::execute("systemctl", {"--user", "stop", "--no-block", m_unit});
    }
}

bool Background::available() { return HiddenDesktop::available(); }

bool Background::allowed() const {
    const auto policy = m_settings.section("computerUse");
    return !m_settings.privateMode() && policy["enabled"].toBool() && policy["allowInteraction"].toBool() && ComputerUse::autonomous(policy);
}

QString Background::start(const QString &task) {
    if (busy())
        return tr("A background task is already running.");
    if (m_settings.privateMode())
        return tr("Turn off Private Mode for background tasks.");
    if (!allowed())
        return tr("Turn on Hands-Free in Settings for background tasks.");
    if (HiddenDesktop::browserOpen())
        return tr("Close Hexpert’s browser first.");
    m_task = task;
    m_clock.start();
    m_unit = "hexpert-background-" + QUuid::createUuid().toString(QUuid::Id128).left(12);
    m_process = new QProcess(this);
    m_process->setStandardErrorFile(QProcess::nullDevice());
    connect(m_process, &QProcess::readyReadStandardOutput, this, &Background::read);
    const auto gone = [this] { end({}, tr("The background task stopped unexpectedly.")); };
    connect(m_process, &QProcess::errorOccurred, this, [gone](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            gone();
    });
    connect(m_process, &QProcess::finished, this, [this, gone] {
        read();
        if (m_process)
            gone();
    });
    // As its own service, everything the task starts ends with it, even after a crash, and it yields to the user's work.
    QStringList arguments{"--user", "--pipe", "--quiet", "--collect", "--unit=" + m_unit};
    for (const auto *property : {"KillMode=control-group", "TimeoutStopSec=4", "RuntimeDirectoryMode=0700", "CPUWeight=40",
                                 "RuntimeMaxSec=3600", "OOMPolicy=stop"})
        arguments << "-p" << property;
    // Hyprland's sockets go in here, and their full path has to stay under 108 characters.
    arguments << "-p" << "RuntimeDirectory=hx-" + m_unit.right(4);
    // The service manager has folders of its own, which can differ from this app's.
    for (const auto *name : {"PATH", "HOME", "LANG", "OMARCHY_PATH", "XDG_DATA_DIRS", "XDG_CONFIG_DIRS", "XDG_STATE_HOME", "XDG_CACHE_HOME"})
        if (qEnvironmentVariableIsSet(name))
            arguments << "-E" << QString("%1=%2").arg(name, qEnvironmentVariable(name));
    for (const auto &[name, place] : {std::pair{"XDG_CONFIG_HOME", QStandardPaths::GenericConfigLocation},
                                      std::pair{"XDG_DATA_HOME", QStandardPaths::GenericDataLocation}})
        arguments << "-E" << QString("%1=%2").arg(name, QStandardPaths::writableLocation(place));
    m_process->start("systemd-run", arguments << QCoreApplication::applicationFilePath() << "--hidden-desktop");
    send({{"task", task}});
    emit changed();
    return {};
}

void Background::send(const QJsonObject &message) {
    m_process->write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
}

void Background::read() {
    while (m_process && m_process->canReadLine()) {
        const auto message = QJsonDocument::fromJson(m_process->readLine()).object();
        const auto type = message["type"].toString();
        if (type == "activity") {
            m_activity = message["text"].toString();
            emit changed();
        } else if (type == "question") {
            m_question = message["text"].toString();
            m_choices = message["choices"].toVariant().toStringList();
            emit changed();
            emit prompted();
        } else if (type == "done") {
            const auto answer = message["answer"].toString();
            const auto error = message["error"].toString();
            end(answer, answer.isEmpty() && error.isEmpty() ? tr("The background task ended without an answer.") : error,
                message["provider"].toString());
        }
    }
}

void Background::end(const QString &answer, const QString &error, const QString &provider) {
    auto *process = std::exchange(m_process, nullptr);
    if (!process)
        return;
    process->disconnect(this);
    connect(process, &QProcess::finished, process, &QObject::deleteLater);
    process->closeWriteChannel();
    if (process->state() == QProcess::NotRunning)
        process->deleteLater();
    const auto task = std::exchange(m_task, {});
    m_activity.clear();
    m_question.clear();
    m_choices.clear();
    emit changed();
    if (!answer.isEmpty() || !error.isEmpty())
        emit finished(task, answer, error, provider, m_clock.elapsed() / 1000.0);
}

// Closing its input lets the browser save first. The service manager ends whatever is left.
void Background::stop() {
    if (!busy())
        return;
    end({}, {});
    QTimer::singleShot(4000, this, [unit = m_unit] { QProcess::startDetached("systemctl", {"--user", "stop", unit}); });
}

void Background::answer(const QString &text) {
    if (!needsAnswer() || text.trimmed().isEmpty())
        return;
    const int picked = SpokenAnswer::choice(m_choices, text);
    send({{"answer", picked < 0 ? text.trimmed() : m_choices[picked]}});
    m_question.clear();
    m_choices.clear();
    emit changed();
}

void Background::decline() {
    if (!needsAnswer())
        return;
    send({{"decline", true}});
    m_question.clear();
    m_choices.clear();
    emit changed();
}

void Background::openBrowser() {
    if (!busy() && available())
        QProcess::startDetached(HiddenDesktop::browser(), HiddenDesktop::browserArguments());
}
