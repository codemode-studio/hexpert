#pragma once

#include <QByteArray>
#include <QString>

// Chromium apps that hide their page still tell the input method which kind of text field has focus.
namespace InputMethod {
// Identifies the focused text field of the app, or is empty for password fields, terminals and no field.
QByteArray focusedField(const QString &app);
QByteArray focusedField(const QString &app, const QString &contexts);
}
