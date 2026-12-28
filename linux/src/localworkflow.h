#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <functional>
#include <optional>

class Router;

class LocalWorkflow {
public:
    enum class Directive {
        None,
        Prepare,
        Approve,
        Execute,
        Submit,
        Complete,
        Handoff,
        Partial,
        Stop,
        Blocked,
        Stale,
        Verify,
    };

    using Callback = std::function<void(Directive)>;

    explicit LocalWorkflow(Router &router);
    ~LocalWorkflow();

    Directive directive() const { return m_directive; }
    int index() const { return m_index; }
    std::optional<int> next() const;
    bool finished() const { return m_directive == Directive::Complete || m_directive == Directive::Handoff; }
    bool handoff() const { return m_directive == Directive::Handoff; }
    bool active() const;

    QJsonObject windowObject(const QJsonObject &target);

    void start(const QJsonArray &steps, const QString &mode, bool handoff, Callback cb);
    void observeOpen(const QString &appId, bool allowed, Callback cb);
    void observe(const QJsonObject &windowTarget, const QJsonValue &target, bool empty,
                 bool destination, bool allowed, Callback cb);
    void approved(const QJsonObject &windowTarget, const QJsonValue &target, bool empty,
                  bool destination, bool allowed, Callback cb);
    void readback(const QString &value, bool focused, bool allowed, Callback cb);
    void confirm(const QJsonObject &windowTarget, bool receipt, bool allowed, Callback cb);
    void unavailable(Callback cb);
    void deny();
    void end(bool cancelled);

    static bool isActiveDirective(Directive directive);
    static bool isSensitiveWindow(const QJsonObject &target);
    static bool policyAllowsApp(const QJsonObject &policy, const QString &appId);
    static bool policyAllowsWindow(const QJsonObject &policy, const QJsonObject &target);
    static bool showsDestination(const QString &destination, const QString &windowTitle,
                                 const QJsonObject &readReply, const QJsonObject &control);
    static bool showsSubmission(const QString &text, const QString &controlId,
                                const QString &expectedName, const QString &expectedRole,
                                const QString &destination, const QString &windowTitle,
                                const QJsonObject &beforeRead, const QJsonObject &afterRead);
    static QJsonObject verificationRead(const QString &windowId, const QString &controlId, bool editorsOnly = false);
    static bool hasExpectedOutput(const QJsonObject &readReply, const QString &expectedText,
                                  const QString &controlId = {}, const QString &label = {},
                                  const std::function<bool(const QJsonObject &)> &echoes = {});

    static QString stoppedError();
    static QString unverifiedError();
    static QString readbackError();

private:
    static Directive parseDirective(const QString &raw);
    QJsonObject buildScope(const QJsonObject &windowTarget, const QJsonValue &target,
                           bool empty, bool destination);
    void sendEvent(const QString &name, QJsonObject fields, Callback cb);

    Router &m_router;
    QString m_id;
    Directive m_directive = Directive::None;
    int m_index = 0;
    QJsonValue m_scope = QJsonValue::Null;
    bool m_started = false;
    bool m_inFlight = false;
    quint64 m_generation = 0;
    QHash<QString, qint64> m_windowIds;
    qint64 m_nextWindowId = 0;
};
