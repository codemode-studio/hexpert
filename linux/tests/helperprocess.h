#pragma once

#include <QProcess>

// The echo proves the child has replaced its process image, so /proc shows the program under test.
inline bool running(QProcess &process) {
    return process.waitForStarted(5000) && process.write("ready\n") > 0 && process.waitForReadyRead(5000);
}
