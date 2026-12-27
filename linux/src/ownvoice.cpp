#include "ownvoice.h"
#include "speech.h"

#include <QtEndian>
#include <cmath>
#include <csignal>
#include <sys/prctl.h>
#include <utility>

namespace {
constexpr qsizetype frameBytes = Speech::rate / 50 * 2;
constexpr qint64 millisecond = Speech::rate / 1000 * 2;
// The cleaned recording arrives a little later than the plain one, and a word starts before it is loud enough to notice.
constexpr qint64 lead = 260 * millisecond;
constexpr qint64 linger = 350 * millisecond;
constexpr double voiceLevel = 0.004;
// The canceller answers within a second. Without an answer, everything counts as the user's voice.
constexpr qint64 patience = 2500 * millisecond;

double loudness(const char *audio) {
    double sum = 0;
    for (qsizetype i = 0; i < frameBytes; i += 2) {
        const double sample = qFromLittleEndian<qint16>(audio + i) / 32768.0;
        sum += sample * sample;
    }
    return std::sqrt(sum / (frameBytes / 2));
}

QByteArray config(const QString &microphone) {
    auto target = microphone;
    target.replace('\\', "\\\\").replace('"', "\\\"");
    return R"(context.properties = { log.level = 0 }
context.spa-libs = { audio.convert.* = audioconvert/libspa-audioconvert  support.* = support/libspa-support }
context.modules = [
  { name = libpipewire-module-rt flags = [ ifexists nofail ] }
  { name = libpipewire-module-protocol-native }
  { name = libpipewire-module-client-node }
  { name = libpipewire-module-adapter }
  { name = libpipewire-module-echo-cancel
    args = {
      monitor.mode = true
      audio.rate = 48000
      audio.channels = 1
      audio.position = [ MONO ]
      capture.props = { node.name = "hexpert-microphone" node.description = "Hexpert" )"
        + (target.isEmpty() ? QByteArray{} : "target.object = \"" + target.toUtf8() + "\" ") + R"(}
      sink.props = { node.name = "hexpert-speakers" node.description = "Hexpert" stream.capture.sink = true }
      source.props = { node.name = ")" + OwnVoice::nodeName + R"(" node.description = "Hexpert" priority.session = 0 }
    }
  }
]
)";
}
}

void SpeakerGate::hear(QByteArrayView cleaned) {
    m_hearing = true;
    m_partial += cleaned;
    qsizetype at = 0;
    for (; at + frameBytes <= m_partial.size(); at += frameBytes)
        if (loudness(m_partial.constData() + at) >= voiceLevel)
            m_lastVoice = m_received;
    m_partial.remove(0, at);
}

QByteArray SpeakerGate::pass(const QByteArray &recorded) {
    m_waiting += recorded;
    m_received += recorded.size();
    QByteArray out;
    // What was said before the first answer waits for it, so a request made right away isn't cut.
    m_gaveUp |= !m_hearing && m_waiting.size() >= patience;
    const qint64 held = m_hearing || m_gaveUp ? lead : patience;
    while (m_waiting.size() - held >= frameBytes) {
        const qint64 position = m_received - m_waiting.size();
        const bool voice = !m_hearing || (m_lastVoice >= 0 && m_lastVoice >= position - linger);
        out += voice ? m_waiting.first(frameBytes) : QByteArray(frameBytes, '\0');
        m_waiting.remove(0, frameBytes);
    }
    return out;
}

QByteArray SpeakerGate::flush() {
    return std::exchange(m_waiting, {});
}

OwnVoice::~OwnVoice() {
    stop();
}

void OwnVoice::start(const QString &microphone) {
    if (active() || !m_config.open())
        return;
    m_config.resize(0);
    m_config.write(config(microphone));
    m_config.close();
    m_gate = {};
    m_canceller = new QProcess(this);
    m_canceller->setStandardOutputFile(QProcess::nullDevice());
    m_canceller->setStandardErrorFile(QProcess::nullDevice());
    m_canceller->setChildProcessModifier([] { prctl(PR_SET_PDEATHSIG, SIGTERM); });
    m_canceller->start("pipewire", {"-c", m_config.fileName()});
    m_recorder = new QProcess(this);
    m_recorder->setStandardErrorFile(QProcess::nullDevice());
    connect(m_recorder, &QProcess::readyReadStandardOutput, this, [this] { m_gate.hear(m_recorder->readAllStandardOutput()); });
    Speech::record(*m_recorder, nodeName, 0);
}

QByteArray OwnVoice::stop() {
    if (!active())
        return {};
    for (auto *process : {std::exchange(m_recorder, nullptr), std::exchange(m_canceller, nullptr)}) {
        process->disconnect(this);
        if (process->state() != QProcess::NotRunning) {
            process->kill();
            process->waitForFinished(500);
        }
        process->deleteLater();
    }
    return m_gate.flush();
}
