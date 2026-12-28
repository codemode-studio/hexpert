#pragma once

#include "computerbatch.h"
#include "actionjob.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPointer>
#include <functional>
#include <optional>

class Actions;

class Habits;

class ToolBroker : public QObject {
    Q_OBJECT

public:
    explicit ToolBroker(Actions &actions);
    ~ToolBroker() override;
    QJsonArray connectProvider(const QString &id);
    void disconnectProvider(const QString &id);
    QString begin(const QString &id, const QString &request, const QString &question, bool connector = false);
    void reviewConnector(const QString &id, const QString &request, const QString &summary, std::function<void(bool)> done);
    void cancelConnector(const QString &id);
    bool end(const QString &id, const QString &request);
    bool deferred(const QString &id) const { return m_followup && id == m_owner; }
    void turnEnded();
    void readWindow(const QJsonObject &window, bool image, std::function<void(QJsonObject)> ready);
    QString namedTool(const QString &id, const QJsonObject &call) const;
    bool available(const QString &id, const QString &tool) const;
    const Habits &habits() const;
    QStringList tools() const;
    static QJsonObject forward(const QString &method, const QJsonObject &params);

signals:
    void waiting(const QString &provider, bool pending);
    void resume(const QString &id, const QString &request, const QString &prompt, const QString &error);

private:
    void accept();
    void receive(QLocalSocket *socket);
    void cancelCall();
    void defer(bool question);
    void continueTurn();
    QJsonObject withItems(QJsonObject answer);
    static QJsonObject page(QJsonObject answer);
    void look(const QJsonObject &window, const QString &tool, const QJsonObject &args, std::function<void(QJsonObject)> ready);
    void finish(const QJsonObject &answer);
    Actions &m_actions;
    ComputerBatch m_batch{m_actions};
    ActionJob m_snapshot;
    QLocalServer m_server;
    QHash<QString, QString> m_tokens;
    QString m_owner;
    QString m_request;
    QString m_ticket;
    QStringList m_items;
    struct Followup {
        bool question;
        bool ended = false;
        std::optional<QJsonObject> reply;
    };
    std::optional<Followup> m_followup;
    QPointer<QLocalSocket> m_call;
    bool m_used = false;
    bool m_connector = false;
};
