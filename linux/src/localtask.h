#pragma once

#include "localworkflow.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>
#include <functional>

class Actions;
class Router;

class LocalTask : public QObject {
    Q_OBJECT

public:
    LocalTask(Actions &actions, Router &router, QObject *parent = nullptr);
    ~LocalTask() override;

    static QJsonArray batchApps(const QJsonArray &apps);

    bool active() const { return m_active; }
    void start(const QString &request, const QJsonObject &decision);
    void cancel();

signals:
    void finished(const QString &answer, const QString &error, const QString &handoff);

private:
    enum class StepKind {
        OpenApp,
        ClickControl,
        TypeText,
        Scroll,
        Hotkey,
        Keys,
        Verify,
    };

    struct Step {
        StepKind kind = StepKind::ClickControl;
        QString appId;
        QString appName;
        QString target;
        QString text;
        QString direction;
        QString key;
        QStringList modifiers;
        QStringList keys;
        QString label;
        bool submit = false;
        bool newWindow = false;
        bool requireEmpty = false;

        QJsonObject workflowOperation() const;
    };

    void clearState();
    void complete(QString answer, QString error, QString handoff);
    void fail(const QString &error);
    void failUnavailable(const QString &error);
    bool leaveToAssistant(const QJsonObject &read);
    QString remainingRequest() const;
    void handleActionError(const QJsonObject &reply, const QString &fallback);

    void startIntegration(const QJsonObject &decision);
    void startMessageDraft(const QString &target, const QString &text, bool requestedSend);
    void runMessageDraft(const QString &recipient, const QString &text, bool requestedSend);

    void startDesktopPlan(QVector<Step> steps, const QString &cloudTask, const QString &planSummary = {});
    void runNextStep();
    void finishPlan();

    void stepOpenApp(const Step &step);
    void stepClickControl(const Step &step);
    void stepTypeText(const Step &step);
    void stepScroll(const Step &step);
    void stepHotkey(const Step &step);
    void stepKeys(const Step &step);
    void stepVerify(const Step &step);

    bool ensureWindowReady(QString &error);
    std::function<void(std::function<void(bool)>)> makeApprovalContinuation(
        const QJsonObject &expectedTarget, const QJsonValue &scopeTarget, bool empty, bool destination);
    void confirmStep(const QJsonObject &afterTarget, bool receipt, const QString &completedLabel,
                     bool clearDestination = false, const QString &newDestination = {},
                     const QString &typedControlId = {});

    void focusWindowAndVerify(const QString &windowId, const QString &appId, const QString &appLabel,
                              std::function<void(const QJsonObject &)> handle);
    void waitForWindowActive(const QString &expectedWindowId, const QString &expectedAppId,
                             const QString &appLabel, int remainingAttempts, int intervalMs,
                             bool checkImmediately, std::function<void(const QJsonObject &)> handle);
    void waitForNewWindow(const QJsonObject &beforeTarget, const QSet<QString> &previousIds,
                          const QVector<int> &delays, int attempt,
                          std::function<void(const QJsonObject &)> handle);
    void readAndPickControl(const QString &query, bool editableOnly, bool filteredFallback,
                            const QString &notFoundError,
                            std::function<void(const QJsonObject &, const QString &, const QJsonObject &)> handle);
    void typeIntoControl(const QJsonObject &control, const QString &snapshot,
                         const QJsonObject &readReply, const Step &step);
    void verifyReadbackAndSubmit(const QString &controlId, const QString &expectedName,
                                 const QString &expectedRole, const QString &destination,
                                 const QString &text);
    void waitForSubmissionReceipt(const QString &controlId, const QString &expectedName,
                                  const QString &expectedRole, const QString &destination,
                                  const QString &text, const QJsonObject &beforeRead,
                                  const QVector<int> &delays, int attempt);
    void sendKeySequence(const QStringList &keys, int keyIndex, const QString &completedLabel);
    void waitForVerifiedOutput(const QString &expectedText, const QVector<int> &delays, int attempt,
                               bool editorsOnly = false);

    Actions &m_actions;
    Router &m_router;
    LocalWorkflow m_workflow;
    bool m_active = false;
    quint64 m_generation = 0;

    QVector<Step> m_steps;
    int m_stepIndex = 0;
    QString m_request;
    QString m_cloudTask;
    QString m_planSummary;
    QStringList m_completed;
    QJsonObject m_windowTarget;
    QString m_windowId;
    QString m_windowApp;
    QString m_windowAppId;
    QString m_destination;
    QString m_lastTypedControlId;
    QTimer m_pollTimer;
};
