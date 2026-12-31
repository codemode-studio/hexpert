#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

class OtherSound;

// Skips, pauses and changes the volume through the player itself, without the assistant.
namespace Media {
enum class Outcome { Done, Failed, Ignored, NeedsAssistant };
struct Result {
    Outcome outcome;
    QString message;
};
// Players on hold count as playing. Pausing one takes it off hold, so it stays paused.
Result run(const QJsonObject &decision, OtherSound &sound, QStringList &onHold);
// Returns the players it paused.
QStringList pausePlaying();
void resume(const QStringList &players);
}
