#pragma once

#include "decisionstore.h"
#include "settings.h"
#include <QJsonArray>
#include <QTimer>
#include <functional>

class Router : public QObject {
    Q_OBJECT
    Q_PROPERTY(DecisionStore *store READ store CONSTANT)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(bool custom READ custom NOTIFY changed)

public:
    explicit Router(Settings &settings);
    ~Router() override;
    DecisionStore *store() { return &m_store; }
    QString status() const { return m_status; }
    bool hasModel() const { return m_status == "ready" || m_status == "loading"; }
    bool custom() const { return m_custom; }
    void decide(const QJsonObject &params, std::function<void(QJsonObject)> handle);
    void speculate(const QJsonObject &params);
    // Works on a decision while the speaker pauses, so `decide` has it at once. Replies with how long the pause must last
    // for the words to count as done.
    void prepare(const QJsonObject &params, std::function<void(QJsonObject)> handle);
    void cancelPrepare();
    // Not what was said on a call, which stays out until it turns out to be for Hexpert.
    QString pendingText() const { return m_method == "decide" ? m_params.value("text").toString() : QString{}; }
    // The words to type for one phrase, and those that were spoken, to pass as `previous` with the next one.
    void dictate(const QString &text, const QString &previous, const QString &style, const QString &language,
                 std::function<void(QJsonObject)> handle);
    void style(const QString &text, const QString &style, const QString &language, std::function<void(QJsonObject)> handle);
    // The part of a phrase heard on a call that is for Hexpert, or nothing.
    void addressed(const QString &text, bool continues, bool answering, std::function<void(QJsonObject)> handle);
    // What the user asked as they came back from standby. No text for any other speech.
    void returned(const QString &text, bool onCall, std::function<void(QJsonObject)> handle);
    // Whether something said during an annotation ends it.
    void endsAnnotation(const QString &text, std::function<void(bool)> handle);
    void pickControl(const QString &query, const QJsonArray &controls, std::function<void(QJsonObject)> handle);
    void cancelPick();
    void workflow(const QJsonObject &params, std::function<void(QJsonObject)> handle);
    void cancelWorkflow();
    void cancel();
    Q_INVOKABLE void configure();

signals:
    void changed();

private:
    void update();
    QProcess *start(bool model);
    QProcess *decider();
    void stop(QProcess *&process);
    void read(QProcess *process);
    void exited(QProcess *process);
    void ask(const QString &method, const QJsonObject &params, std::function<void(QJsonObject)> handle);
    void askRules(const QString &method, const QJsonObject &params, std::function<void(QJsonObject)> handle);
    void request(QProcess *process);
    void complete(const QJsonObject &result);
    void completePick(const QJsonObject &result);
    void completeWorkflow(const QJsonObject &result);

    Settings &m_settings;
    DecisionStore m_store;
    QProcess *m_rules = nullptr;
    QProcess *m_model = nullptr;
    QProcess *m_pending = nullptr;
    QProcess *m_picker = nullptr;
    QTimer m_pickTimeout;
    QTimer m_workflowTimeout;
    std::function<void(QJsonObject)> m_pick;
    std::function<void(QJsonObject)> m_workflow;
    std::function<void(QJsonObject)> m_handler;
    std::function<void(QJsonObject)> m_prepared;
    QString m_method;
    QJsonObject m_params;
    QString m_server;
    QString m_file;
    QString m_status;
    bool m_custom = false;
    int m_id = 0;
    int m_pickId = 0;
    int m_prepareId = 0;
    int m_workflowId = 0;
    int m_sequence = 0;
};
