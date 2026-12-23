#pragma once

#include <QProcess>

namespace Speech {
constexpr int seconds = 15;
constexpr int dictationSeconds = 120;
constexpr int rate = 16000;
constexpr int maxBytes = seconds * rate * 2;
QString executable();
QByteArray wavHeader(quint32 bytes);
void record(QProcess &process, const QString &microphone, int limit = seconds, bool system = false);
bool transcribe(QProcess &process, const QByteArray &pcm, const QString &model, const QString &language);
}
