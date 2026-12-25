#pragma once

#include <QString>
#include <atspi/atspi.h>
#include <functional>

// Chromium lets accessibility tools read its text fields but not edit them.
namespace WebField {
// Returns a new reference, or null. `known` tells an empty answer from a failed query.
AtspiAccessible *focused(AtspiAccessible *window, bool *known = nullptr);
QString text(AtspiAccessible *field);
// Everything a page says, including what's scrolled out of view. Fields are left out.
QString page(AtspiAccessible *document, int longest);
QString beforeCaret(AtspiAccessible *field);
bool changed(const QString &before, const QString &after, const QString &inserted, bool replaced);
bool insert(AtspiAccessible *field, const QString &text, bool replace,
            const std::function<bool(const QString &mods, const QString &key)> &press, QString *error);
}
