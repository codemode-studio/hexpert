#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>
#include <functional>

class Actions;

class ComputerBatch : public QObject {
    Q_OBJECT

public:
    explicit ComputerBatch(Actions &actions, QObject *parent = nullptr);
    ~ComputerBatch() override;

    static QJsonObject definition();
    void run(const QJsonObject &args, std::function<void(QJsonObject)> reply);
    void cancel();

private:
    enum class StepKind {
        Click,
        Type,
        Key,
        Scroll,
        Menu,
        Wait,
        Verify,
        Focus,
    };

    struct Target {
        QString windowId;
        QString app;
        bool parse(const QJsonObject &obj, QString &error);
        QJsonObject resolve(const QJsonObject &policy) const;
    };

    struct Step {
        StepKind kind = StepKind::Click;
        QString actionName;
        Target target;
        QString query;
        QString controlId;
        int element = -1;
        QString snapshot;
        bool hasExpectedName = false;
        QString expectedName;
        bool hasExpectedRole = false;
        QString expectedRole;
        QString text;
        bool replace = false;
        bool hasExpectedText = false;
        QString expectedText;
        bool hasExpectedLength = false;
        int expectedLength = 0;
        bool hasExpectedCaret = false;
        int expectedCaret = 0;
        bool submit = false;
        QString key;
        QStringList modifiers;
        QString direction;
        int amount = 3;
        QStringList path;
        int ms = 250;
    };

    struct Plan {
        Target target;
        QVector<Step> steps;
    };

    static bool parseArgs(const QJsonObject &args, Plan &plan, QString &error);
    static QString requiredTool(const Step &step);

    void clearState();
    bool checkPolicy(QString &error, const QString &tool = {}) const;
    bool ensureWindowReady(QString &error, bool requireSameTitle);
    void runAction(const QString &tool, const QJsonObject &args, std::function<void(const QJsonObject &)> cb);
    void schedule(int delayMs, std::function<void()> cb);

    void runNextStep();
    void runFromPicture();
    void completeStep(const QJsonObject &outcome);
    void finishSuccess();
    void finishRecovery(const QString &message, const QJsonObject &readReply = {}, bool uncertain = false);
    void finishError(const QString &message, bool cancelled = false, bool uncertain = false);
    bool openedPage() const;
    void finishWindowChanged(const QString &message, bool uncertain = false);
    void readSuggestions(const QString &previous, bool arrived, int reads);
    void deliverReply(const QJsonObject &payload);

    void focusAndVerify(const QJsonObject &expectedTarget, bool isStep);
    void waitForFocusActive(const QString &windowId, const QJsonObject &expectedTarget, bool isStep,
                            const QVector<int> &delays, int attempt);

    void runClickStep(const Step &step);
    void resolveClickTarget(const Step &step, bool filteredFallback, int attempt);
    void runTypeStep(const Step &step);
    void resolveTypeTarget(const Step &step, bool filteredFallback, int attempt);
    void executeType(const Step &step, const QJsonObject &control, const QString &snapshot,
                     const QJsonObject &expectedTarget);
    void verifyTypedAndSubmit(const Step &step, const QString &controlId, const QString &expectedName,
                              const QString &expectedRole, const QJsonObject &expectedTarget);
    void runKeyStep(const Step &step);
    void runScrollStep(const Step &step);
    void resolveScrollTarget(const Step &step, bool filteredFallback);
    void runMenuStep(const Step &step);
    void runWaitStep(const Step &step);
    void runVerifyStep(const Step &step);
    void pollVerify(const Step &step, const QVector<int> &delays, int attempt, bool editorsOnly = false);
    void runFocusStep(const Step &step);

    Actions &m_actions;
    QTimer m_timer;
    bool m_active = false;
    bool m_stepInFlight = false;
    quint64 m_generation = 0;
    std::function<void(QJsonObject)> m_reply;

    QVector<Step> m_steps;
    int m_stepIndex = 0;
    int m_completed = 0;
    QJsonArray m_verified;
    QJsonArray m_outcomes;
    QJsonObject m_windowTarget;
    QString m_windowId;
    QJsonObject m_cachedRead;
    QString m_lastTypedControlId;
    struct Typed {
        QString text;
        QJsonObject field;
        QJsonObject window;
        bool submitted = false;
    } m_typed;
    QString m_unproven;
    bool m_choosing = false;
    QJsonObject m_initialTarget;
};
