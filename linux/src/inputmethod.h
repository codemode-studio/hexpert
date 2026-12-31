#pragma once

#include <QString>

// Chromium apps that hide their page still tell the input method which kind of text field has focus.
namespace InputMethod {
// Password fields and terminals don't count.
bool hasFocusedField(const QString &app);
bool hasFocusedField(const QString &app, const QString &contexts);
}
