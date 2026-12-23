#include "download.h"
#include <QNetworkReply>
#include <utility>

Download::~Download() {
    cancel();
}

void Download::get(const QUrl &url, qint64 limit) {
    cancel();
    start(url, limit);
}

void Download::file(const QUrl &url, const QString &path, const QByteArray &digest, qint64 limit, bool exact) {
    cancel();
    m_output.setFileName(path);
    if (digest.size() != 64 || !m_output.open(QIODevice::NewOnly | QIODevice::WriteOnly, QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        fail(tr("Could not save the download. Check available storage."));
        return;
    }
    m_sha.reset();
    m_digest = digest;
    m_exact = exact;
    start(url, limit);
}

void Download::start(const QUrl &url, qint64 limit) {
    m_limit = limit;
    QNetworkRequest request{url};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(m_output.isOpen() ? 90000 : 15000);
    request.setRawHeader("User-Agent", "Hexpert");
    m_reply = m_http.get(request);
    m_reply->setReadBufferSize(1024 * 1024);
    connect(m_reply, &QNetworkReply::readyRead, this, &Download::consume);
    connect(m_reply, &QNetworkReply::finished, this, [this] {
        if (m_reply->error() != QNetworkReply::NoError || m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute) != 200) {
            fail(m_reply->errorString());
            return;
        }
        if (!consume())
            return;
        if (m_output.isOpen() && ((m_exact && m_output.pos() != m_limit) || !m_output.flush() || m_sha.result().toHex() != m_digest)) {
            fail(tr("Download verification failed."));
            return;
        }
        m_output.close();
        m_reply->deleteLater();
        m_reply = nullptr;
        const auto data = std::exchange(m_data, {});
        emit finished(data);
    });
}

bool Download::consume() {
    const auto chunk = m_reply->readAll();
    const auto bytes = (m_output.isOpen() ? m_output.pos() : m_data.size()) + chunk.size();
    if (bytes > m_limit || (m_output.isOpen() && m_output.write(chunk) != chunk.size())) {
        fail(tr("Could not save the download. Check available storage."));
        return false;
    }
    if (m_output.isOpen())
        m_sha.addData(chunk);
    else
        m_data.append(chunk);
    emit progress(bytes, m_reply->header(QNetworkRequest::ContentLengthHeader).toLongLong());
    return m_reply != nullptr;
}

void Download::cancel() {
    if (m_reply) {
        m_reply->disconnect(this);
        m_reply->abort();
        m_reply->deleteLater();
        m_reply = nullptr;
    }
    m_output.close();
    m_data.clear();
}

void Download::fail(const QString &message) {
    cancel();
    emit failed(message);
}
