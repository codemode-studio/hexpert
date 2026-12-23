#include "speechcatalog.h"
#include "speech.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

SpeechCatalog::SpeechCatalog() {
    m_timeout.setSingleShot(true);
    m_hex.setStandardErrorFile(QProcess::nullDevice());
    connect(&m_timeout, &QTimer::timeout, &m_hex, &QProcess::kill);
    connect(&m_hex, &QProcess::finished, this, &SpeechCatalog::finished);
    connect(&m_service, &HexService::finished, this, [this](const QJsonDocument &doc) {
        emit loaded(doc.isArray() ? QJsonValue(doc.array()) : QJsonValue{}, m_defaultName);
    });
    connect(&m_hex, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            m_timeout.stop();
            emit loaded({}, {});
        }
    });
}

SpeechCatalog::~SpeechCatalog() {
    if (m_hex.state() != QProcess::NotRunning) {
        m_hex.disconnect(this);
        m_hex.kill();
        m_hex.waitForFinished(1000);
    }
}

void SpeechCatalog::refresh() {
    if (m_hex.state() != QProcess::NotRunning || m_service.busy())
        return;
    m_models = {};
    m_defaultName.clear();
    const auto program = Speech::executable();
    if (program.isEmpty()) {
        emit loaded({}, {});
        return;
    }
    m_timeout.start(8000);
    m_hex.start(program, {"model", "list", "--json"});
}

void SpeechCatalog::finished(int code, QProcess::ExitStatus status) {
    const auto output = m_hex.readAllStandardOutput();
    const auto args = m_hex.arguments();
    if (status == QProcess::NormalExit && args.contains("list")) {
        const auto reply = QJsonDocument::fromJson(output).object();
        if (code == 3 && reply.value("code") == "not-running") {
            const auto program = Speech::executable();
            if (program.isEmpty()) {
                m_timeout.stop();
                emit loaded({}, {});
                return;
            }
            m_hex.start(program, {"model", "status"});
            return;
        }
        if (!code)
            m_models = reply.value("models");
    } else if (status == QProcess::NormalExit && args.contains("status")) {
        const auto fields = output.trimmed().split('\t');
        if (!code && fields.size() >= 3 && fields.first() == "installed")
            m_defaultName = QString::fromUtf8(fields.at(2));
        m_timeout.stop();
        m_service.catalog();
        return;
    }
    m_timeout.stop();
    emit loaded(m_models, m_defaultName);
}
