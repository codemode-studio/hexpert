#include "chatgpt.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>

QString ChatGpt::helper() {
    return QCoreApplication::applicationDirPath() + '/' + command;
}

ChatGpt::ChatGpt(const QString &program) : m_program(program) {}

ChatGpt::~ChatGpt() {
    drop();
}

QString ChatGpt::step() const {
    switch (m_state) {
    case SignedOut: return m_problem.isEmpty() ? tr("Not signed in") : m_problem;
    case InBrowser: return tr("Finish in your browser");
    case SettingUp: return tr("Setting up… %1%").arg(m_percent);
    case SignedIn: break;
    }
    return {};
}

void ChatGpt::refresh() {
    if (!m_process && m_problem.isEmpty())
        run("status", m_state);
}

void ChatGpt::signIn() {
    run("sign-in", InBrowser);
}

void ChatGpt::cancel() {
    // ChatGPT already approved it, so stopping now has to sign out again.
    if (m_state == SettingUp)
        return signOut();
    drop();
    set(SignedOut);
}

void ChatGpt::signOut() {
    run("sign-out", SignedOut);
}

void ChatGpt::remove() {
    run("remove", SignedOut);
}

void ChatGpt::run(const QString &command, State state) {
    drop();
    m_problem.clear();
    m_percent = 0;
    set(state);
    m_process = new QProcess(this);
    m_process->setStandardErrorFile(QProcess::nullDevice());
    connect(m_process, &QProcess::readyReadStandardOutput, this, &ChatGpt::read);
    const auto ended = [this] {
        read();
        const bool signedIn = m_state == SignedIn;
        const bool wasSigningIn = m_process->arguments().contains("sign-in");
        drop();
        if (wasSigningIn && !signedIn && m_problem.isEmpty())
            m_problem = tr("The sign-in stopped. Try again.");
        if (!signedIn)
            set(SignedOut);
        else if (wasSigningIn)
            emit connected();
    };
    connect(m_process, &QProcess::finished, this, ended);
    connect(m_process, &QProcess::errorOccurred, this, [this, ended](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            ended();
    });
    m_process->start(m_program, {command});
}

void ChatGpt::read() {
    while (m_process && m_process->canReadLine())
        receive(QJsonDocument::fromJson(m_process->readLine()).object());
}

void ChatGpt::receive(const QJsonObject &event) {
    const auto kind = event["event"].toString();
    if (kind == "open") {
        if (const QUrl url(event["url"].toString()); url.scheme() == "https")
            emit open(url);
    } else if (kind == "progress") {
        m_percent = event["percent"].toInt();
        emit changed();
    } else if (kind == "authorized") {
        set(SettingUp);
    } else if (kind == "status") {
        m_email = event["email"].toString();
        set(event["signedIn"].toBool() ? SignedIn : SignedOut);
    } else if (kind == "failed") {
        m_problem = event["message"].toString();
        set(SignedOut);
    }
}

void ChatGpt::set(State state) {
    m_state = state;
    emit changed();
}

void ChatGpt::drop() {
    if (!m_process)
        return;
    m_process->disconnect(this);
    // The helper stops when its input closes, and signing out goes on even if the app quits.
    m_process->closeWriteChannel();
    m_process->setParent(nullptr);
    connect(m_process, &QProcess::finished, m_process, &QObject::deleteLater);
    if (m_process->state() == QProcess::NotRunning)
        m_process->deleteLater();
    m_process = nullptr;
}
