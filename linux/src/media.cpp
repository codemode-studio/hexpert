#include "media.h"

#include "othersound.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusVariant>
#include <QVariantMap>
#include <algorithm>

namespace {
using Media::Outcome;
using Media::Result;
constexpr int timeoutMs = 400;
const QString path = "/org/mpris/MediaPlayer2";
const QString base = "org.mpris.MediaPlayer2";
const QString controls = "org.mpris.MediaPlayer2.Player";

QString tr(const char *text) { return QCoreApplication::translate("Backend", text); }

struct Player {
    QString service, name, entry, status;
    bool canSkip = false, canGoBack = false;

    bool call(const QString &method) const {
        const auto reply = QDBusConnection::sessionBus().call(
            QDBusMessage::createMethodCall(service, path, controls, method), QDBus::Block, timeoutMs);
        return reply.type() == QDBusMessage::ReplyMessage;
    }
};

QVariantMap properties(const QString &service, const QString &interface) {
    auto message = QDBusMessage::createMethodCall(service, path, "org.freedesktop.DBus.Properties", "GetAll");
    message << interface;
    const auto reply = QDBusConnection::sessionBus().call(message, QDBus::Block, timeoutMs);
    return reply.type() == QDBusMessage::ReplyMessage ? qdbus_cast<QVariantMap>(reply.arguments().value(0)) : QVariantMap{};
}

QList<Player> players(const QJsonObject &decision) {
    QList<Player> found;
    const auto bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return found;
    const auto id = decision["appId"].toString();
    const QStringList services = bus.interface()->registeredServiceNames().value();
    for (const auto &service : services) {
        if (!service.startsWith(base + '.'))
            continue;
        const auto about = properties(service, base);
        const auto state = properties(service, controls);
        const Player player{service, about["Identity"].toString(), about["DesktopEntry"].toString() + ".desktop",
                            state["PlaybackStatus"].toString(), state["CanGoNext"].toBool(), state["CanGoPrevious"].toBool()};
        if (id.isEmpty() || player.entry == id || player.name.compare(decision["appName"].toString(), Qt::CaseInsensitive) == 0)
            found.append(player);
    }
    // A music app comes before a browser tab, which usually has nothing to skip to.
    std::stable_partition(found.begin(), found.end(), [](const Player &player) { return player.canSkip; });
    return found;
}

QList<Player> with(const QList<Player> &all, const QString &status) {
    QList<Player> matching;
    std::copy_if(all.begin(), all.end(), std::back_inserter(matching), [&](const Player &player) { return player.status == status; });
    return matching;
}

Result control(const QString &command, const QJsonObject &decision, QStringList &onHold) {
    auto all = players(decision);
    if (command != "play")
        for (auto &player : all)
            if (onHold.contains(player.service))
                player.status = "Playing";
    const auto playing = with(all, "Playing");
    const auto paused = with(all, "Paused");
    const auto nothing = [&]() -> Result {
        if (decision["vague"].toBool())
            return {Outcome::Ignored, {}};
        if (command == "play" || decision.contains("appId"))
            return {Outcome::NeedsAssistant, {}};
        return {Outcome::Failed, tr("Nothing is playing.")};
    };
    const Result failed{Outcome::Failed, tr("The player didn’t respond.")};
    if (command == "pause") {
        if (playing.isEmpty())
            return nothing();
        const auto stopped = std::count_if(playing.begin(), playing.end(), [&](const Player &player) {
            onHold.removeAll(player.service);
            return player.call("Pause");
        });
        return stopped == playing.size() ? Result{Outcome::Done, tr("Paused.")} : failed;
    }
    if (command == "play") {
        if (!playing.isEmpty())
            return {Outcome::Done, tr("Already playing.")};
        if (paused.isEmpty())
            return nothing();
        return paused.first().call("Play") ? Result{Outcome::Done, tr("Playing.")} : failed;
    }
    const bool next = command == "next";
    const auto candidates = playing.isEmpty() && !decision["vague"].toBool() ? paused : playing;
    if (candidates.isEmpty())
        return nothing();
    const auto player = std::find_if(candidates.begin(), candidates.end(), [&](const Player &player) { return next ? player.canSkip : player.canGoBack; });
    if (player == candidates.end())
        return {Outcome::Failed, tr("%1 can’t change tracks.").arg(candidates.first().name)};
    if (!player->call(next ? "Next" : "Previous"))
        return failed;
    return {Outcome::Done, next ? tr("Skipped.") : tr("Went back.")};
}

Result changeVolume(const QString &command, const QJsonObject &decision, OtherSound &sound) {
    if (decision["vague"].toBool() && with(players({}), "Playing").isEmpty())
        return {Outcome::Ignored, {}};
    const Result failed{Outcome::Failed, tr("Could not change the volume.")};
    if (command == "mute" || command == "unmute") {
        const bool mute = command == "mute";
        return OtherSound::mute(mute) ? Result{Outcome::Done, mute ? tr("Muted.") : tr("Sound on.")} : failed;
    }
    const auto now = sound.chosen();
    if (!now)
        return failed;
    const double amount = decision["amount"].toDouble() / 100;
    const double target = std::clamp(command == "set_volume" ? amount : *now + amount, 0., std::max(1., *now));
    const bool wantsSound = command == "set_volume" ? target > 0 : amount > 0;
    if (!sound.choose(target) || (wantsSound && !OtherSound::mute(false)))
        return failed;
    return {Outcome::Done, tr("Volume %1%.").arg(qRound(target * 100))};
}
}

Result Media::run(const QJsonObject &decision, OtherSound &sound, QStringList &onHold) {
    const auto command = decision["command"].toString();
    if (command.endsWith("volume") || command.endsWith("mute"))
        return changeVolume(command, decision, sound);
    if (command == "next" || command == "previous" || command == "play" || command == "pause")
        return control(command, decision, onHold);
    return {Outcome::NeedsAssistant, {}};
}

QStringList Media::pausePlaying() {
    QStringList paused;
    for (const auto &player : with(players({}), "Playing"))
        if (player.call("Pause"))
            paused.append(player.service);
    return paused;
}

void Media::resume(const QStringList &services) {
    for (const auto &player : with(players({}), "Paused"))
        if (services.contains(player.service))
            player.call("Play");
}
