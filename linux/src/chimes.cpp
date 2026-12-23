#include "chimes.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QStandardPaths>
#include <utility>

namespace {
constexpr qint64 staleMs = 1000;
constexpr int killDelayMs = 250;
}

Chimes::Chimes(QObject *parent) : QObject(parent) {
    m_dispatch.setSingleShot(true);
    connect(&m_dispatch, &QTimer::timeout, this, &Chimes::startNext);
}

Chimes::~Chimes() {
    m_dispatch.stop();
    m_pending.reset();
    QList<QProcess *> processes = std::exchange(m_retiring, {});
    if (m_active)
        processes.append(std::exchange(m_active, nullptr));
    for (auto *process : processes) {
        process->disconnect();
        if (process->state() != QProcess::NotRunning)
            process->terminate();
    }
    for (auto *process : processes) {
        if (process->state() != QProcess::NotRunning && !process->waitForFinished(killDelayMs)) {
            process->kill();
            process->waitForFinished(1000);
        }
        delete process;
    }
}

void Chimes::play(Sound sound) {
    if (m_active)
        retire(std::exchange(m_active, nullptr));
    m_pending = sound;
    m_asked.restart();
    m_dispatch.start(0);
}

void Chimes::stop() {
    m_dispatch.stop();
    m_pending.reset();
    if (m_active)
        retire(std::exchange(m_active, nullptr));
}

QString Chimes::resourcePath(Sound sound) {
    switch (sound) {
    case Sound::Listening:
        return QStringLiteral(":/sounds/minimal-on.wav");
    case Sound::Stopped:
        return QStringLiteral(":/sounds/minimal-off.wav");
    case Sound::Question:
        return QStringLiteral(":/sounds/question.wav");
    }
    return {};
}

QString Chimes::fileName(Sound sound) {
    switch (sound) {
    case Sound::Listening:
        return QStringLiteral("minimal-on.wav");
    case Sound::Stopped:
        return QStringLiteral("minimal-off.wav");
    case Sound::Question:
        return QStringLiteral("question.wav");
    }
    return {};
}

QString Chimes::ensureFile(Sound sound) {
    const int key = static_cast<int>(sound);
    if (const auto cached = m_files.value(key); !cached.isEmpty() && QFileInfo::exists(cached))
        return cached;
    QFile resource(resourcePath(sound));
    if (!resource.open(QIODevice::ReadOnly))
        return {};
    const QByteArray data = resource.readAll();
    if (data.isEmpty())
        return {};
    if (!m_dir || !m_dir->isValid()) {
        m_dir = std::make_unique<QTemporaryDir>(QDir::temp().filePath(QStringLiteral("hexpert-chimes-XXXXXX")));
        if (!m_dir->isValid()) {
            m_dir.reset();
            return {};
        }
    }
    const QString path = m_dir->filePath(fileName(sound));
    QFile out(path);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return {};
    out.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    if (out.write(data) != data.size() || !out.flush()) {
        out.close();
        QFile::remove(path);
        return {};
    }
    m_files.insert(key, path);
    return path;
}

void Chimes::startNext() {
    if (!m_pending)
        return;
    const Sound sound = *std::exchange(m_pending, std::nullopt);
    if (m_asked.isValid() && m_asked.hasExpired(staleMs))
        return;
    const auto program = QStandardPaths::findExecutable(QStringLiteral("pw-play"));
    if (program.isEmpty())
        return;
    const auto path = ensureFile(sound);
    if (path.isEmpty())
        return;
    if (m_active)
        retire(std::exchange(m_active, nullptr));
    auto *process = new QProcess(this);
    process->setStandardInputFile(QProcess::nullDevice());
    process->setStandardOutputFile(QProcess::nullDevice());
    process->setStandardErrorFile(QProcess::nullDevice());
    connect(process, &QProcess::finished, this, [this, process](int, QProcess::ExitStatus) {
        cleanup(process);
    });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            cleanup(process);
    });
    m_active = process;
    process->start(program, {QStringLiteral("--media-role"), QStringLiteral("Notification"), path});
}

void Chimes::retire(QProcess *process) {
    if (!process)
        return;
    if (!m_retiring.contains(process))
        m_retiring.append(process);
    if (process->state() == QProcess::NotRunning) {
        cleanup(process);
        return;
    }
    if (process->state() == QProcess::Starting)
        connect(process, &QProcess::started, process, &QProcess::terminate);
    else
        process->terminate();
    QTimer::singleShot(killDelayMs, process, [process = QPointer<QProcess>(process)] {
        if (process && process->state() != QProcess::NotRunning)
            process->kill();
    });
}

void Chimes::cleanup(QProcess *process) {
    if (!process)
        return;
    if (m_active == process)
        m_active = nullptr;
    m_retiring.removeAll(process);
    process->disconnect(this);
    process->deleteLater();
}
