#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace Integrations {
QJsonObject status();
QJsonObject test(const QString &key);
QJsonObject tools(const QJsonObject &enabled);
QString integration(const QString &tool);
QJsonObject inspectShortcut(const QString &name);
QJsonObject runShortcut(const QString &name, const QString &expectedDigest);
QJsonObject perform(const QString &tool, const QJsonObject &arguments);
bool isAddress(const QString &value);
QJsonObject resolveRecipient(const QString &name, const QJsonArray &contacts);
}
