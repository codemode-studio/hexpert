#pragma once

#include "agentsession.h"
#include "history.h"
#include "monitor.h"
#include "replyboard.h"
#include "settings.h"
#include <QDeadlineTimer>
#include <QElapsedTimer>

class ToolBroker;

class Assistant : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList providers READ providers NOTIFY providersChanged)
    Q_PROPERTY(QStringList order READ order NOTIFY providersChanged)
    Q_PROPERTY(bool available READ available NOTIFY providersChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool stopped READ stopped NOTIFY changed)
    Q_PROPERTY(int queuedCount READ queuedCount NOTIFY changed)
    Q_PROPERTY(QString question READ question NOTIFY changed)
    Q_PROPERTY(QString answer READ answer NOTIFY changed)
    Q_PROPERTY(QString provider READ provider NOTIFY changed)
    Q_PROPERTY(QString activity READ activity NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(double firstWords READ firstWords NOTIFY changed)
    Q_PROPERTY(QVariantList cards READ cards NOTIFY changed)
    // Whether the first card is still wanted, or was closed or left behind.
    Q_PROPERTY(bool latestShown READ latestShown NOTIFY changed)
    // The replies that stay on screen beside the first card, oldest first.
    Q_PROPERTY(QStringList earlierReplies READ earlierReplies NOTIFY repliesChanged)

public:
    enum Mode { Personal, Meeting };
    enum class MeetingSource { Unshared, Hexpert, Hex };
    Assistant(Settings &settings, History &history, Mode mode = Personal, ToolBroker *broker = nullptr);
    ~Assistant() override;
    QVariantList providers() const;
    QStringList order() const;
    bool available() const;
    bool busy() const { return m_busy; }
    bool stopped() const { return m_stopped; }
    int queuedCount() const { return m_queue.size(); }
    bool enqueue(const QString &text);
    QString dequeue();
    void discardQueue();
    void addConversation(QJsonObject &params) const;
    void withdraw();
    void learned(const QString &habit);
    QString question() const {
        return m_question.isEmpty() && !m_earlier.isEmpty() ? m_earlier.first().toMap()["question"].toString() : m_question;
    }
    QString answer() const;
    QString provider() const;
    QString activity() const;
    QString error() const;
    double firstWords() const;
    QVariantList cards() const;
    bool latestShown() const;
    bool showsReplies() const { return !m_replies.ids().isEmpty(); }
    QStringList earlierReplies() const { return m_shownReplies; }
    Q_INVOKABLE QVariantMap reply(const QString &id) const;
    Q_INVOKABLE void closeReply(const QString &id);
    Q_INVOKABLE void reopenReply();
    // Keeps or erases replies for the assistant, and says which are left.
    QJsonObject arrangeReplies(const QJsonObject &arguments);
    void activateMeeting(const QString &id, MeetingSource source = MeetingSource::Unshared);
    bool ask(const QString &question, const QString &kind = "task", const QString &transcript = {},
             const QJsonObject &context = {});
    // Work Hexpert starts itself. With a report the provider only writes the news and gets no tools.
    bool wake(const QString &title, const QString &prompt, const QString &task);
    Monitoring::Outcome wakeOutcome() const;
    void beginLocal(const QString &question);
    void finishLocal(const QString &answer, const QString &error);
    // An answer a provider already gave elsewhere, shown as its own.
    void tell(const QString &title, const QString &message);
    void present(const QString &question, const QString &answer, const QString &error, const QString &provider, double seconds);
    Q_INVOKABLE void refreshProviders();
    Q_INVOKABLE bool enable(const QString &id, bool enabled, bool select = false, const QString &expectedCommand = {});
    Q_INVOKABLE bool reorder(const QStringList &ids);
    Q_INVOKABLE void check(const QString &id);
    Q_INVOKABLE void selectOption(const QString &id, const QString &key, const QString &choice);
    Q_INVOKABLE void showModel(const QString &id, const QString &model, bool show);
    Q_INVOKABLE void stop();
    // The user stopped Hexpert, so its replies leave the screen too.
    Q_INVOKABLE void stopAndClear();
    Q_INVOKABLE void retry();
    Q_INVOKABLE void reset();
    Q_INVOKABLE bool forget();

signals:
    void requested();
    void changed();
    void repliesChanged();
    void cleared();
    void providersChanged();
    void enabledProvidersChanged();
    void finished();
    void cancelLocal();
    void retryLocal(const QString &question);

private:
    struct Attempt {
        QString text;
        QString error;
        QString activity;
        double firstWords = -1;
        bool sent = false;
        bool done = false;
        bool abstained = false;
    };
    struct MeetingContext {
        QString transcript;
        QString instructions;
    };
    struct LocalAction {
        QElapsedTimer at;
        QString text;
    };
    QStringList meetingUpdate(const QString &id);
    void recordLocalAction(const QString &question, const QString &answer);
    QStringList takeLocalSince(bool include);
    void configure();
    void connectSession(const QJsonObject &spec);
    void updateOptions(const QJsonObject &spec);
    void rememberOptions(const AgentSession *session);
    void beginTurn(const QString &question, const QString &kind, const QString &transcript,
                   const QStringList &providers, bool local);
    void prime();
    void start(const QString &id);
    void advance(const QString &id);
    void complete(const QString &id, const QString &outcome, const QString &error = {}, bool replaced = false);
    QStringList candidates() const;
    void discoverOptions();
    void probe(QJsonObject spec, const QString &model = {});
    void clearProbes();
    void dropProbes(const QString &id);
    QStringList active() const;
    QVariantMap card() const;
    QString latestId() const;
    bool asked() const;
    void updateReplies();
    QStringList replySummaries() const;
    void endConversation();
    void disconnectAll();

    Settings &m_settings;
    History &m_history;
    Mode m_mode;
    ToolBroker *m_broker;
    QJsonObject m_config;
    QList<QJsonObject> m_specs;
    QHash<QString, AgentSession *> m_sessions;
    struct Probe {
        AgentSession *loading = nullptr;
        QVariantList options;
        QString error;
        bool checking = false;
    };
    QHash<QPair<QString, QString>, Probe> m_probes;
    QHash<QString, QDeadlineTimer> m_limited;
    bool m_inspectProviders = false;
    QString m_group;
    MeetingSource m_source = MeetingSource::Unshared;
    QString m_request;
    QString m_question;
    QString m_kind;
    QString m_transcript;
    QString m_instructions;
    QHash<QString, MeetingContext> m_sent;
    QString m_primer;
    QString m_redirect;
    QJsonObject m_context;
    bool m_local = false;
    QString m_presenting;
    QStringList m_learned;
    QStringList m_queue;
    QList<LocalAction> m_localSince;
    QStringList m_turnLocalSince;
    bool m_withdrawn = false;
    bool m_turnWithdrawn = false;
    QElapsedTimer m_idle;
    QElapsedTimer m_lastDesktop;
    bool m_desktopTask = false;
    bool m_desktopOptions = false;
    bool m_preserveEffort = false;
    int m_turns = 0;
    int m_knowledgeRevision = 0;
    QHash<QString, Attempt> m_attempts;
    QStringList m_pending;
    QTimer m_headStart;
    QString m_backup;
    QString m_conversation;
    QStringList m_order;
    QVariantList m_earlier;
    ReplyBoard m_replies;
    QStringList m_shownReplies;
    // The local card tells the user something they didn't ask for, so it stays like a reply.
    bool m_news = false;
    QElapsedTimer m_clock;
    bool m_busy = false;
    bool m_stopped = false;
    bool m_abstained = false;
    bool m_private = false;
};
