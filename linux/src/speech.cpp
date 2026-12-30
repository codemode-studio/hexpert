#include "speech.h"
#include "ownvoice.h"
#include "modelstore.h"
#include "settings.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <sys/mman.h>
#include <unistd.h>

namespace {
QString tr(const char *text) { return QCoreApplication::translate("Speech", text); }
}

namespace Speech {

QString executable() {
    const auto configured = Settings::hexPath();
    if (!configured.isEmpty()) {
        if (configured.contains(QChar::Null))
            return {};
        const auto trimmed = configured.trimmed();
        if (trimmed.isEmpty())
            return {};
        const auto expanded = trimmed.startsWith(QStringLiteral("~/"))
            ? QDir::home().filePath(trimmed.mid(2))
            : trimmed;
        if (!QDir::isAbsolutePath(expanded))
            return {};
        const QFileInfo info(expanded);
        if (!info.exists() || !info.isFile() || !info.isExecutable())
            return {};
        return QDir::cleanPath(info.absoluteFilePath());
    }
    const auto here = QCoreApplication::applicationDirPath();
    for (const auto *place : {"/../lib/hexpert/hex", "/hex"}) {
        const QFileInfo info(QDir::cleanPath(here + place));
        if (info.isFile() && info.isExecutable())
            return info.filePath();
    }
    const auto found = QStandardPaths::findExecutable(QStringLiteral("hex"));
    return found.isEmpty() ? QString{} : QDir::cleanPath(QFileInfo(found).absoluteFilePath());
}

QString problem() {
    if (!executable().isEmpty())
        return {};
    return Settings::hexPath().isEmpty() ? tr("Reinstall Hexpert. Its speech engine is missing.")
        : tr("Hexpert can’t run the file set as hexPath in config.json.");
}

void record(QProcess &process, const QString &microphone, int limit, bool system) {
    QStringList args{"--raw", "--rate", QString::number(rate), "--channels", "1",
                     "--format", "s16"};
    if (limit)
        args << "--sample-count" << QString::number(limit * rate);
    if (system)
        args << "--properties" << "{ stream.capture.sink = true }";
    else if (!microphone.isEmpty())
        args << "--target" << microphone;
    // Until the source is there it waits, instead of recording the default microphone.
    if (microphone == OwnVoice::nodeName)
        args << "--properties" << "{ node.dont-fallback = true node.linger = true }";
    args << "-";
    // pw-record holds back 128 ms of sound at a time when its output is a pipe.
    if (QStandardPaths::findExecutable("stdbuf").isEmpty() || QStandardPaths::findExecutable("pw-record").isEmpty())
        process.start("pw-record", args);
    else
        process.start("stdbuf", QStringList{"-o0", "pw-record"} + args);
}

QByteArray wavHeader(quint32 bytes) {
    QByteArray header;
    QDataStream wav(&header, QIODevice::WriteOnly);
    wav.setByteOrder(QDataStream::LittleEndian);
    wav.writeRawData("RIFF", 4);
    wav << quint32(36 + bytes);
    wav.writeRawData("WAVEfmt ", 8);
    wav << quint32(16) << quint16(1) << quint16(1) << quint32(rate) << quint32(rate * 2) << quint16(2) << quint16(16);
    wav.writeRawData("data", 4);
    wav << bytes;
    return header;
}

float loudness(QByteArrayView pcm) {
    double sum = 0;
    for (qsizetype i = 0; i + 1 < pcm.size(); i += 2) {
        const double sample = qFromLittleEndian<qint16>(pcm.data() + i) / 32768.0;
        sum += sample * sample;
    }
    return std::sqrt(sum / std::max<qsizetype>(1, pcm.size() / 2));
}

bool transcribe(QProcess &process, const QByteArray &pcm, const QString &model, const QString &language) {
    const auto program = executable();
    if (program.isEmpty())
        return false;
    // Hex probes a seekable file. A memfd keeps the WAV out of the filesystem.
    QFile audio;
    const int fd = memfd_create("hexpert.wav", MFD_CLOEXEC);
    if (fd < 0)
        return false;
    if (!audio.open(fd, QIODevice::WriteOnly, QFileDevice::AutoCloseHandle)) {
        close(fd);
        return false;
    }
    if (audio.write(wavHeader(pcm.size())) != 44 || audio.write(pcm) != pcm.size() || !audio.flush())
        return false;

    process.setStandardInputFile(QString("/proc/self/fd/%1").arg(fd));
    const auto directory = ModelStore::directory(model);
    if (!directory.isEmpty())
        process.setProcessEnvironment(ModelStore::environment(directory));
    QStringList args{"transcribe", "--json"};
    if (!model.isEmpty())
        args << "--model" << model;
    if (!language.isEmpty())
        args << "--language" << language;
    process.start(program, args << "/dev/stdin");
    return true;
}
}
