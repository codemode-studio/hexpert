#pragma once

#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QProcess>
#include <QTimer>

class HexService : public QObject {
    Q_OBJECT

public:
    HexService();
    ~HexService() override;
    void catalog();
    void transcribe(const QString &model, const QString &language, const QByteArray &audio);
    void stop();
    bool busy() const { return !m_route.isEmpty(); }

signals:
    void finished(const QJsonDocument &response);

private:
    void begin(const QString &directory);
    void readHandshake();
    void send();
    void finish(const QJsonDocument &response = {});
    QNetworkAccessManager m_http;
    QProcess *m_process = nullptr;
    QPointer<QNetworkReply> m_reply;
    QTimer m_timeout;
    QUrl m_endpoint;
    QByteArray m_token;
    QUrl m_route;
    QByteArray m_audio;
};
