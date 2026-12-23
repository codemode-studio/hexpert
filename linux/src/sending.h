#pragma once

#include <QDateTime>
#include <QString>
#include <QVariantList>

// Whether a message the assistant writes should be sent or held, from the user's words and habits.
namespace Sending {
bool saysToSend(const QString &request);
QString note(const QString &request, const QString &habits, int reminders);
int reminders(const QString &request, const QVariantList &earlier, const QDateTime &habitsChanged, const QDateTime &now);
}
