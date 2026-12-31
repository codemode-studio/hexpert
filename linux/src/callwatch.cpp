#include "callwatch.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QHash>
#include <QSet>

CallWatch::CallWatch(QObject *parent) : QObject(parent) {
    connect(&m_dump, &QProcess::finished, this, [this](int code) {
        finish(code == 0 ? QJsonDocument::fromJson(m_dump.readAllStandardOutput()).array() : QJsonArray{});
    });
    connect(&m_dump, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            finish({});
    });
}

CallWatch::~CallWatch() {
    m_dump.disconnect(this);
    m_dump.kill();
    m_dump.waitForFinished(150);
}

void CallWatch::finish(const QJsonArray &objects) {
    m_objects = objects;
    m_speakers = speakersPlaying(objects);
    const bool active = inCall(objects);
    if (std::exchange(m_active, active) != active)
        emit changed();
    if (const auto then = std::exchange(m_then, {}))
        then();
    emit refreshed();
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

int CallWatch::speakersPlaying(const QJsonArray &objects) {
    QString name;
    bool playing = false;
    for (const QJsonValue object : objects) {
        for (const QJsonValue entry : object["metadata"].toArray())
            if (entry["key"] == "default.audio.sink")
                name = entry["value"]["name"].toString();
        const auto props = object["info"]["props"].toObject();
        playing |= props["media.class"] == "Stream/Output/Audio" && object["info"]["state"] == "running" && !props.contains("node.link-group");
    }
    if (!playing || name.isEmpty() || name.startsWith("bluez_output"))
        return 0;
    for (const QJsonValue object : objects)
        if (object["info"]["props"]["node.name"] == name)
            return object["id"].toInt();
    return 0;
}
