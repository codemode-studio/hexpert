#pragma once

#include "hexservice.h"

class Transcriber : public QObject {
    Q_OBJECT

public:
    Transcriber();
    ~Transcriber() override;
    void preview(const QByteArray &audio, const QString &model, const QString &language);
    void recognize(const QByteArray &audio, const QString &model, const QString &language);
    void stop();
    bool busy() const { return m_cli || m_service.busy(); }

signals:
    // Empty when the recording has no words so far, or they couldn't be read.
    void previewReady(const QString &text);
    void finished(const QString &text, const QString &problem);

private:
    void start(const QByteArray &audio, const QString &model, const QString &language, bool preview = false);
    void fallback();
    void complete(const QString &text, const QString &problem = {});

    HexService m_service;
    QTimer m_idle;
    QProcess *m_cli = nullptr;
    QString m_model;
    QString m_language;
    QByteArray m_audio;
    QByteArray m_previewAudio;
    QString m_previewText;
    QByteArray m_finalAudio;
    bool m_simple = false;
};
