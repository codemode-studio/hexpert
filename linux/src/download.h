#pragma once

#include <QCryptographicHash>
#include <QFile>
#include <QNetworkAccessManager>

class Download : public QObject {
    Q_OBJECT

public:
    ~Download() override;
    void get(const QUrl &url, qint64 limit);
    void file(const QUrl &url, const QString &path, const QByteArray &digest, qint64 limit, bool exact = false);
    void cancel();

signals:
    void progress(qint64 bytes, qint64 total);
    void finished(const QByteArray &data);
    void failed(const QString &message);

private:
    void start(const QUrl &url, qint64 limit);
    bool consume();
    void fail(const QString &message);
    QNetworkAccessManager m_http;
    QNetworkReply *m_reply = nullptr;
    QCryptographicHash m_sha{QCryptographicHash::Sha256};
    QByteArray m_digest;
    QFile m_output;
    QByteArray m_data;
    qint64 m_limit = 0;
    bool m_exact = false;
};
