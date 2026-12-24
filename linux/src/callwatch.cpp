#include "callwatch.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QHash>
#include <QSet>

CallWatch::CallWatch(QObject *parent) : QObject(parent) {
    connect(&m_dump, &QProcess::finished, this, [this](int code) {
        finish(code == 0 && inCall(QJsonDocument::fromJson(m_dump.readAllStandardOutput()).array()));
    });
    connect(&m_dump, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            finish(false);
    });
}

CallWatch::~CallWatch() {
    m_dump.disconnect(this);
    m_dump.kill();
    m_dump.waitForFinished(150);
}

void CallWatch::finish(bool active) {
    if (std::exchange(m_active, active) != active)
        emit changed();
    if (const auto then = std::exchange(m_then, {}))
        then();
}

void CallWatch::check(std::function<void()> then) {
    m_then = std::move(then);
    refresh();
}

void CallWatch::refresh() {
    if (m_dump.state() == QProcess::NotRunning)
        m_dump.start("pw-dump", {"-N"});
}

// A call listens and plays at once. Recorders and dictation tools only listen, and linked streams only pass sound on.
bool CallWatch::inCall(const QJsonArray &objects) {
    QHash<int, int> apps;
    for (const QJsonValue object : objects)
        if (object["type"].toString().endsWith(":Client"))
            apps.insert(object["id"].toInt(), object["info"]["props"]["application.process.id"].toVariant().toInt());
    QSet<int> listening, playing;
    for (const QJsonValue object : objects) {
        const auto props = object["info"]["props"].toObject();
        const auto kind = props["media.class"].toString();
        const int app = apps.value(props["client.id"].toVariant().toInt());
        if (!app || props.contains("node.link-group"))
            continue;
        if (kind == "Stream/Input/Audio")
            listening.insert(app);
        else if (kind == "Stream/Output/Audio")
            playing.insert(app);
    }
    return listening.intersects(playing);
}
