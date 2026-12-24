#pragma once

#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

// A second desktop nobody sees, where Hexpert does a task while the user keeps working. It has its own Hyprland, message
// bus and browser, and its app list holds only that browser, so nothing it opens can reach the user's desktop.
namespace HiddenDesktop {
bool available();
// Whether this process runs on the hidden desktop.
bool active();
QString browser();
QStringList browserArguments();
// The hidden desktop and a sign-in window share one profile, and only one of them can have it open.
bool browserOpen();
// Hexpert's folder in the user's own data. The hidden desktop keeps the rest of its data to itself.
QString userData();
// The assistant's own process keeps the user's folders.
void restoreFolders(QProcessEnvironment &environment);
// Brings the desktop up, then replaces itself with run().
int start();
int run(int &argc, char **argv);
}
