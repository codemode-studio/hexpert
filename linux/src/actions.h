#pragma once

#include "settings.h"
#include "actionjob.h"
#include "inputguard.h"
#include "habits.h"
#include "monitors.h"
#include <QRectF>
#include <QTimer>
#include <functional>

class Desktop;

class Actions : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool pending READ pending NOTIFY changed)
    Q_PROPERTY(bool reviewRequired READ reviewRequired NOTIFY changed)
    Q_PROPERTY(bool needsAnswer READ needsAnswer NOTIFY changed)
    Q_PROPERTY(QString question READ question NOTIFY changed)
    Q_PROPERTY(QString detail READ detail NOTIFY changed)
    Q_PROPERTY(QStringList choices READ choices NOTIFY changed)
    Q_PROPERTY(QString verb READ verb NOTIFY changed)
    Q_PROPERTY(QVariantList applications READ applications NOTIFY applicationsChanged)
    Q_PROPERTY(QVariantMap integrations READ integrations NOTIFY integrationsChanged)
    Q_PROPERTY(bool driving READ driving NOTIFY changed)
    Q_PROPERTY(bool waiting READ waiting NOTIFY changed)
    Q_PROPERTY(QString activity READ activity NOTIFY changed)
    Q_PROPERTY(Monitors *monitors READ monitors CONSTANT)

public:
    using Reply = std::function<void(QJsonObject)>;
    using Authorization = std::function<void(std::function<void(bool)>)>;
    Actions(Settings &settings, Desktop &desktop, Habits &habits);
    ~Actions() override;
    QString begin(const QString &question);
    void reviewConnector(const QString &summary, std::function<void(bool)> done);
    void cancel();
    void run(const QString &tool, QJsonObject arguments, Reply reply, Authorization authorization = {},
             std::function<void()> defer = {});
    bool busy() const { return bool(m_reply); }
    bool pending() const { return !m_question.isEmpty(); }
    bool reviewRequired() const { return pending() && m_settings.privateMode() && !m_reviewed; }
    bool needsAnswer() const { return pending() && !reviewRequired() && m_verb.isEmpty(); }
    QString question() const { return reviewRequired() ? QString{} : m_question; }
    QString detail() const { return reviewRequired() ? QString{} : m_detail; }
    QStringList choices() const { return reviewRequired() ? QStringList{} : m_choices; }
    QString verb() const { return m_verb; }
    QVariantList applications() const { return m_apps; }
    QVariantMap integrations() const { return m_integrations; }
    bool driving() const { return m_guard.watching(); }
    bool waiting() const { return bool(m_whenStill); }
    bool drive(std::function<void()> ready);
    void releaseInput();
    QString activity() const { return m_activity; }
    void adopt(const QJsonObject &window, const QJsonObject &read);
    static QString pausedError();
    static QString windowLabel(const QJsonObject &window);
    bool readsPicture(const QString &windowId) const { return m_readWindow == windowId && m_lastRead["source"] == "screen"; }
    QJsonObject policy() const;
    bool canDrive() const;
    // Takes no notice of speech until the user is back. Returns false when Hexpert isn't listening on its own.
    std::function<bool()> goIdle;
    // Shows another workspace. Returns what went wrong, if anything.
    std::function<QString(const QJsonObject &)> switchWorkspace;
    // Keeps or erases earlier replies. Returns which are left.
    std::function<QJsonObject(const QJsonObject &)> arrangeReplies;
    // What the user last dictated, or nothing when it has to stay private.
    std::function<QString()> lastDictation;
    // Records what the user shows on the screen. Returns what is in the way, if anything.
    std::function<QString()> annotate;
    Monitors *monitors() { return &m_monitors; }
    const Habits &habits() const { return m_habits; }
    bool deferred() const { return m_deferred; }
    QJsonObject tools() const;
    Q_INVOKABLE void refreshApplications();
    Q_INVOKABLE void refreshIntegrations();
    Q_INVOKABLE void answer(const QString &text);
    Q_INVOKABLE void review();
    Q_INVOKABLE void approve();
    Q_INVOKABLE void decline();

signals:
    void changed();
    void prompted();
    void applicationsChanged();
    void integrationsChanged();
    void takeover();
    // The user used the mouse or keyboard, so the step under way stopped. The request goes on once they pause.
    void paused();
    void learned(const QString &habit);
    void highlighted(QRectF bounds);

private:
    void finish(const QJsonObject &result);
    void clearPrompt();
    void ask();
    void confirm(const QString &question, const QString &detail, const QString &verb, std::function<void()> perform);
    void execute();
    QJsonObject learnWord(const QString &word);
    void useText();
    void computerAction();
    void pauseForUser();
    void startWorker();
    void workerFinished(QJsonObject result);
    void stopDriving();
    Settings &m_settings;
    Desktop &m_desktop;
    Habits &m_habits;
    Monitors m_monitors;
    QVariantList m_apps;
    QVariantMap m_integrations;
    bool m_loadingApps = false;
    bool m_loadingIntegrations = false;
    QJsonObject m_integrationTools;
    InputGuard m_guard;
    std::function<void()> m_whenStill;
    QString m_activity;
    bool m_settingsApproved = false;
    QJsonObject m_window;
    QJsonObject m_lastRead;
    QString m_readWindow;
    QJsonObject m_capturedWindow;
    QString m_screenshot;
    QString m_request;
    QString m_tool;
    QJsonObject m_args;
    QString m_question;
    bool m_reviewed = false;
    bool m_deferred = false;
    QString m_detail;
    QStringList m_choices;
    QString m_verb;
    std::function<void()> m_approved;
    std::function<void()> m_defer;
    Authorization m_authorize;
    quint64 m_actionId = 0;
    Reply m_reply;
    QTimer m_deadline;
    ActionJob m_job;
};
