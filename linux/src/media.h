#pragma once

#include <QJsonObject>
#include <QString>

class OtherSound;

// Skips, pauses and changes the volume through the player itself, without the assistant.
namespace Media {
enum class Outcome { Done, Failed, Ignored, NeedsAssistant };
struct Result {
    Outcome outcome;
    QString message;
};
Result run(const QJsonObject &decision, OtherSound &sound);
}
