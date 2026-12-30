#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QProcess>
#include <QSet>
#include <QTimer>
#include <QVariantList>
#include <functional>

class ToolBroker;

class AgentSession : public QObject {
    Q_OBJECT

public:
    explicit AgentSession(QJsonObject spec, QObject *parent, ToolBroker *broker = nullptr,
                          bool searchTranscripts = false, bool meetingControls = false,
                          bool externalTranscripts = false);
    ~AgentSession() override;
    QString id() const { return m_spec["id"].toString(); }
    QString name() const { return m_spec["name"].toString(id()); }
    QString error() const { return m_error; }
    bool usageLimited() const { return m_usageLimited; }
    bool ready() const { return m_state == Ready || m_state == Prompting; }
    bool started() const { return m_state != Offline; }
    bool hasContext() const { return m_hasContext; }
    bool supportsImage() const { return m_supportsImage; }
    bool canRedirect() const {
        return m_state == Prompting && m_steering && m_redirect.isEmpty()
            && !m_turnAllowConnectors && !m_nextAllowConnectors && !m_pendingConnector.active;
    }
    QVariantList options() const { return m_options; }
    QJsonObject selectedOptions() const;
    bool prepareOptions(const QJsonObject &computerUse = {}, bool preserveEffort = false);
    // False while the options are the ones App Control picked for a desktop task.
    bool usesSavedOptions() const { return m_prepareComputerUse.isEmpty(); }
    // Takes new saved options without restarting. The provider hears about them from prepareOptions.
    void updateSpec(const QJsonObject &spec);
    static bool sameProcess(QJsonObject a, QJsonObject b);
    static void markModels(QVariantList &options, const QJsonObject &spec);
    void start();
    void setTurnMode(bool repliesOnly, bool allowConnectors);
    void prompt(const QString &text, const QJsonObject &image = {});
    void resolveConnector(bool allowed);
    // Ends the turn and keeps the conversation, or closes a provider that ignores the request.
    void cancel();
    // The turn already did or said something, so another provider must not repeat it.
    bool acted() const { return m_acted; }
    void close();

signals:
    void changed();
    void chunk(const QString &text);
    void activity(const QString &label);
    void connectorRequested(const QString &summary);
    void connectorCancelled();
    void completed(const QString &reason);

private:
    enum State { Offline, Initializing, Connecting, Configuring, Ready, Prompting, Cancelling };
    enum class ReplyPosition { Start, Text, AfterTool };
    struct PendingOption {
        QString id;
        QString category;
        QString value;
        QString model;
    };
    struct ConnectorCall {
        QString summary;
    };
    struct AnnouncedToolMeta {
        bool terminal = false;
        bool hasName = false;
        QString name;
        bool hasRawInput = false;
        QJsonValue rawInput;
    };
    struct PendingConnector {
        bool active = false;
        QJsonValue rpcId;
        QString callId;
        int turnId = 0;
        QJsonObject allowResult;
        QJsonObject rejectResult;
    };
    void request(State state, const QString &method, const QJsonObject &params);
    void write(QJsonObject message);
    void receive(const QJsonObject &message, bool duplicateKeys = false);
    QJsonObject permission(const QJsonObject &params, bool duplicateKeys);
    bool requestConnectorReview(const QJsonValue &rpcId, const QJsonObject &params, bool duplicateKeys);
    void cancelPendingConnector(bool notifyProvider, bool useReject = false);
    void clearConnectorState(bool notifyProvider);
    void trackActivity(const QString &callId, const QString &tool);
    void finishActivity(const QString &callId);
    void clearActivity(bool emitSignal);
    QString currentActivity() const;
    QString recognizedAllowedTool(const QJsonObject &update, const QString &callId) const;
    void deliverText(const QString &text);
    void deliverUnsettledText();
    void resetTurnOutputState(bool preserveCutOff);
    bool allowsMcpTool(const QString &server, const QString &tool) const;
    void read();
    void exchange(int limitMs, const std::function<bool(QProcess &)> &more);
    bool updateOptions(const QJsonArray &options, bool replaceIfEmpty = true);
    void configure();
    bool stepPrepare(bool emitWhenDone);
    void sendSetOption(const QString &key, const QString &category, const QString &value);
    void recordDefaults(bool onlyMissing);
    QString activeModel() const;
    QString defaultModelValue(const QVariantMap &option) const;
    QJsonArray connectBroker();
    bool isRejected(const QString &category, const QString &key, const QString &value) const;
    void fail(const QString &error, bool usageLimited = false);
    void abandon();

    QJsonObject m_spec;
    ToolBroker *m_broker;
    bool m_searchTranscripts = false;
    bool m_meetingControls = false;
    bool m_externalTranscripts = false;
    bool m_hexAttached = false;
    bool m_externalHexAttached = false;
    bool m_meetingsAttached = false;
    // The provider was started with Hexpert's tools instead of getting them with the session.
    bool m_configuredServers = false;
    bool m_sentMcpServers = false;
    bool m_mcpFallback = false;
    QHash<QString, QJsonObject> m_announced;
    bool m_waiting = false;
    QProcess *m_process = nullptr;
    QTimer m_timeout;
    State m_state = Offline;
    int m_sequence = 0;
    int m_prompt = 0;
    bool m_steering = false;
    bool m_acted = false;
    bool m_refused = false;
    int m_continued = 0;
    bool m_supportsImage = false;
    QString m_redirect;
    QJsonObject m_earlyReply;
    QString m_error;
    bool m_usageLimited = false;
    QString m_session;
    QString m_directory;
    QVariantList m_options;
    QSet<QString> m_configured;
    QHash<QString, QString> m_defaults;
    QSet<QString> m_rejectedOptions;
    bool m_optionsUnsupported = false;
    PendingOption m_pendingOption;
    bool m_preparing = false;
    bool m_prepareAfterCancel = false;
    QJsonObject m_prepareComputerUse;
    bool m_preparePreserveEffort = false;
    QSet<QString> m_prepareAttempted;
    QHash<QString, QString> m_prepareTargets;
    bool m_hasContext = false;
    bool m_repliesOnly = false;
    bool m_turnRepliesOnly = false;
    bool m_nextAllowConnectors = false;
    bool m_turnAllowConnectors = false;
    ReplyPosition m_replyPosition = ReplyPosition::Start;
    QString m_unsettledText;
    bool m_replying = false;
    QString m_messageId;
    QString m_cutOffMessageId;
    QList<QPair<QString, QString>> m_activity;
    QHash<QString, ConnectorCall> m_connectors;
    QHash<QString, AnnouncedToolMeta> m_connectorUpdates;
    QSet<QString> m_reviewed;
    PendingConnector m_pendingConnector;
    QTimer m_connectorTimeout;
};
