#include "transcriber.h"
#include "speech.h"
#include "speechsegments.h"

#include <QJsonObject>

Transcriber::Transcriber() {
    m_idle.setSingleShot(true);
    connect(&m_idle, &QTimer::timeout, this, &Transcriber::stop);
    connect(&m_service, &HexService::finished, this, [this](const QJsonDocument &doc) {
        const auto text = doc.object().value("transcript");
        if (text.isString())
            complete(text.toString());
        else {
            m_service.stop();
            m_simple = true;
            fallback();
        }
    });
}

Transcriber::~Transcriber() {
    stop();
}

void Transcriber::stop() {
    m_idle.stop();
    m_audio.clear();
    m_previewAudio.clear();
    m_previewText.clear();
    m_finalAudio.clear();
    m_service.stop();
    m_simple = false;
    if (m_cli) {
        m_cli->disconnect(this);
        if (m_cli->state() != QProcess::NotRunning) {
            m_cli->kill();
            m_cli->waitForFinished(1000);
        }
        m_cli->deleteLater();
        m_cli = nullptr;
    }
}

void Transcriber::preview(const QByteArray &audio, const QString &model, const QString &language) {
    if (audio.isEmpty() || busy())
        return;
    start(audio, model, language, true);
}

void Transcriber::recognize(const QByteArray &audio, const QString &model, const QString &language) {
    const auto prefix = std::exchange(m_previewAudio, {});
    const auto draft = std::exchange(m_previewText, {});
    if (!prefix.isEmpty() && m_model == model && m_language == language && audio.startsWith(prefix)
        && SpeechSegments::quiet(QByteArrayView(audio).sliced(prefix.size()))) {
        if (busy()) {
            m_finalAudio = audio;
            return;
        }
        if (!draft.isEmpty()) {
            emit finished(draft, {});
            return;
        }
    }
    start(audio, model, language);
}

void Transcriber::start(const QByteArray &audio, const QString &model, const QString &language, bool preview) {
    if (m_model != model || m_cli || m_service.busy())
        stop();
    m_idle.stop();
    if (preview) {
        m_previewAudio = audio;
        m_previewText.clear();
    }
    m_model = model;
    m_language = language;
    m_audio = audio;
    if (m_simple)
        fallback();
    else
        m_service.transcribe(model, language, audio);
}

void Transcriber::fallback() {
    auto *process = new QProcess(this);
    m_cli = process;
    process->setStandardErrorFile(QProcess::nullDevice());
    connect(process, &QProcess::finished, this, [this, process](int code, QProcess::ExitStatus status) {
        const auto reply = QJsonDocument::fromJson(process->readAllStandardOutput()).object();
        if (status == QProcess::NormalExit && !code && reply["status"] == "transcript" && reply["text"].isString())
            complete(reply["text"].toString());
        else if (reply["code"] == "model-unavailable")
            complete({}, tr("Choose an installed model in Settings."));
        else if (status == QProcess::NormalExit && code == 4)
            complete({});
        else
            complete({}, tr("Hex could not transcribe the recording."));
    });
    connect(process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            complete({}, tr("Hex could not transcribe the recording."));
    });
    QTimer::singleShot(60000, process, &QProcess::kill);
    if (!Speech::transcribe(*process, m_audio, m_model, m_language))
        complete({}, tr("Could not prepare the recording."));
}

void Transcriber::complete(const QString &text, const QString &problem) {
    if (m_cli) {
        m_cli->disconnect(this);
        m_cli->deleteLater();
        m_cli = nullptr;
    }
    m_audio.clear();
    m_idle.start(120000);
    const auto finalAudio = std::exchange(m_finalAudio, {});
    const auto words = text.trimmed();
    if (!m_previewAudio.isEmpty()) {
        if (!words.isEmpty() && problem.isEmpty())
            m_previewText = words;
        else
            m_previewAudio.clear();
        emit previewReady(m_previewText);
    } else if (!finalAudio.isEmpty() && (words.isEmpty() || !problem.isEmpty()))
        start(finalAudio, m_model, m_language);
    else
        emit finished(words, problem);
}
