#pragma once

#include <QJsonObject>
#include <QProcess>
#include <QTimer>

class HexFollower : public QObject {
    Q_OBJECT

public:
    HexFollower();
    ~HexFollower() override;
    void enable(bool enabled);
    static bool validId(const QString &id);

signals:
    void snapshot(const QJsonObject &meeting, const QString &transcript, const QString &latest, qint64 seconds);
    void failed(const QString &message);

private:
    void check();
    void load(const QJsonObject &meeting);
    QProcess m_hex;
    QTimer m_timer;
    QTimer m_timeout;
    QString m_id;
    qint64 m_modified = 0;
    qint64 m_size = 0;
};
