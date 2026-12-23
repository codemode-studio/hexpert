#pragma once

#include <QStringList>
#include <optional>

namespace SpokenAnswer {
// Whether a reply is only a yes or a no.
std::optional<bool> plain(const QString &reply);
// Stricter, for allowing an action: "okay" and "right" also turn up in talk with other people.
std::optional<bool> approval(const QString &reply);
// The choice a reply names by its label or by number, as in "the second one", or -1.
int choice(const QStringList &choices, const QString &reply);
}
