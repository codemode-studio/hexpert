#pragma once

#include "meeting.h"

#include <QLocalServer>
#include <QLocalSocket>
#include <QPointer>

class Control : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool pending READ pending NOTIFY changed)
    Q_PROPERTY(bool stopping READ stopping NOTIFY changed)
    Q_PROPERTY(QString title READ title NOTIFY changed)

public:
    Control(Settings &settings, Meeting &meeting);
    bool listen();
    static QJsonObject call(const QString &method, const QJsonObject &arguments = {});
    bool pending() const { return m_request && !m_approved; }
    bool stopping() const { return !m_id.isEmpty(); }
    QString title() const { return m_title; }
    Q_INVOKABLE void respond(bool allow);

signals:
    void changed();
    void showRequest();
    void activate(const QString &action);

private:
    void accept();
    void handle(QLocalSocket *socket);
    void finish(const QJsonObject &result);
    Settings &m_settings;
    Meeting &m_meeting;
    QLocalServer m_server;
    QPointer<QLocalSocket> m_request;
    bool m_approved = false;
    QString m_title;
    QString m_id;
};
