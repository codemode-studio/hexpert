#pragma once

#include "hexservice.h"
#include <QJsonValue>
#include <QProcess>
#include <QTimer>

class SpeechCatalog : public QObject {
    Q_OBJECT

public:
    SpeechCatalog();
    ~SpeechCatalog() override;
    void refresh();

signals:
    void loaded(const QJsonValue &models, const QString &defaultName);

private:
    void finished(int code, QProcess::ExitStatus status);
    HexService m_service;
    QProcess m_hex;
    QTimer m_timeout;
    QString m_defaultName;
    QJsonValue m_models;
};
