#pragma once

#include <QtTypes>

// Reads the state of the terminal sessions running inside an app.
namespace Terminal {
bool asksForPassword(qint64 pid);
// False when a session may hide a password prompt, or when there is no session to check.
bool acceptsText(qint64 pid);
}
