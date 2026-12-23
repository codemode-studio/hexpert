#include "hexservice.h"
#include "modelstore.h"
#include "speech.h"
#include "vocabulary.h"

#include <QNetworkProxy>
#include <QNetworkReply>
#include <QUrlQuery>

HexService::HexService() {
    m_http.setProxy(QNetworkProxy::NoProxy);
    m_http.setRedirectPolicy(QNetworkRequest::ManualRedirectPolicy);
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this, [this] { finish(); });
}

HexService::~HexService() {
    stop();
}

void HexService::catalog() {
    m_route = QUrl("/models");
    begin({});
}

void HexService::transcribe(const QString &model, const QString &language, const QByteArray &audio) {
    m_route = QUrl("/transcriptions");
    QUrlQuery query;
    if (!model.isEmpty())
        query.addQueryItem("model", model);
    if (!language.isEmpty())
        query.addQueryItem("language", language);
    m_route.setQuery(query);
    m_audio = Speech::wavHeader(audio.size()) + audio;
    begin(ModelStore::directory(model));
}

void HexService::begin(const QString &directory) {
    const auto program = Speech::executable();
    if (program.isEmpty()) {
        finish();
        return;
    }
    const auto vocabStamp = Vocabulary::settingsStamp(directory);
    if (m_process
        && (m_process->program() != program
            || m_process->property("hexpert.engineDir").toString() != directory
            || m_process->property("hexpert.vocabStamp").toByteArray() != vocabStamp)) {
        const auto route = m_route;
        const auto audio = m_audio;
        stop();
        m_route = route;
        m_audio = audio;
    }
    m_timeout.start(8000);
    if (m_process) {
        send();
        return;
    }
    m_process = new QProcess(this);
    m_process->setProperty("hexpert.engineDir", directory);
    m_process->setProperty("hexpert.vocabStamp", vocabStamp);
    m_process->setStandardErrorFile(QProcess::nullDevice());
    if (!directory.isEmpty())
        m_process->setProcessEnvironment(ModelStore::environment(directory));
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            finish();
    });
    connect(m_process, &QProcess::finished, this, [this] { finish(); });
    connect(m_process, &QProcess::readyReadStandardOutput, this, &HexService::readHandshake);
    m_process->start(program, {"service", "--embedded"});
}

void HexService::readHandshake() {
    if (!m_token.isEmpty()) {
        m_process->readAllStandardOutput();
        return;
    }
    if (!m_process->canReadLine())
        return;
    const auto ready = QJsonDocument::fromJson(m_process->readLine()).object();
    const QUrl url(ready.value("url").toString());
    const auto token = ready.value("token").toString().toUtf8();
    if (ready.value("type") != "ready" || ready.value("pid").toInteger() != m_process->processId()
        || url.scheme() != "http" || url.host() != "127.0.0.1" || url.port() <= 0
        || !url.userInfo().isEmpty() || token.isEmpty() || token.contains('\n') || token.contains('\r')) {
        finish();
        return;
    }
    m_endpoint = url;
    m_token = token;
    send();
}

void HexService::send() {
    QNetworkRequest request(m_endpoint.resolved(m_route));
    request.setRawHeader("Authorization", "Bearer " + m_token);
    if (m_audio.isEmpty())
        m_reply = m_http.get(request);
    else {
        m_timeout.start(60000);
        request.setHeader(QNetworkRequest::ContentTypeHeader, "audio/wav");
        m_reply = m_http.post(request, m_audio);
    }
    connect(m_reply, &QNetworkReply::finished, this, [this] {
        const auto status = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto response = m_reply->error() == QNetworkReply::NoError && status == 200
            ? QJsonDocument::fromJson(m_reply->readAll()) : QJsonDocument{};
        m_reply->deleteLater();
        m_reply = nullptr;
        finish(response);
    });
}

void HexService::finish(const QJsonDocument &response) {
    const bool pending = busy();
    m_timeout.stop();
    m_route.clear();
    m_audio.clear();
    if (response.isNull() || response.isArray())
        stop();
    if (pending)
        emit finished(response);
}

void HexService::stop() {
    m_timeout.stop();
    if (m_reply) {
        m_reply->disconnect(this);
        m_reply->abort();
        m_reply->deleteLater();
        m_reply = nullptr;
    }
    if (m_process) {
        m_process->disconnect(this);
        m_process->closeWriteChannel();
        if (m_process->state() != QProcess::NotRunning && !m_process->waitForFinished(300)) {
            m_process->kill();
            m_process->waitForFinished(1000);
        }
        m_process->deleteLater();
        m_process = nullptr;
    }
    m_route.clear();
    m_audio.clear();
    m_endpoint.clear();
    m_token.clear();
}
