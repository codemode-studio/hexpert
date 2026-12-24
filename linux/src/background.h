#pragma once

#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QProcess>
#include <QStringList>

class Settings;

// One task at a time on the hidden desktop. Its questions have the same shape as those in Actions, so the island shows them alike.
class Background : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available CONSTANT)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QString task READ task NOTIFY changed)
    Q_PROPERTY(QString activity READ activity NOTIFY changed)
    Q_PROPERTY(bool pending READ needsAnswer NOTIFY changed)
    Q_PROPERTY(bool needsAnswer READ needsAnswer NOTIFY changed)
    Q_PROPERTY(bool reviewRequired READ reviewRequired CONSTANT)
    Q_PROPERTY(QString question READ question NOTIFY changed)
    Q_PROPERTY(QString detail READ detail NOTIFY changed)
    Q_PROPERTY(QStringList choices READ choices NOTIFY changed)

public:
    explicit Background(Settings &settings);
    ~Background() override;
    static bool available();
    bool busy() const { return m_process; }
    QString task() const { return m_task; }
    QString activity() const { return m_activity; }
    bool needsAnswer() const { return !m_question.isEmpty(); }
    bool reviewRequired() const { return false; }
    QString question() const { return m_question; }
    QString detail() const { return needsAnswer() ? m_task : QString{}; }
    QStringList choices() const { return m_choices; }
    // Returns why the task can't start, or nothing.
    QString start(const QString &task);
    Q_INVOKABLE void stop();
    Q_INVOKABLE void answer(const QString &text);
    Q_INVOKABLE void decline();
    // Opens Hexpert's own browser on the user's desktop, to sign in to sites.
    Q_INVOKABLE void openBrowser();

signals:
    void changed();
    void prompted();
    void finished(const QString &task, const QString &answer, const QString &error, const QString &provider, double seconds);

private:
    bool allowed() const;
    void read();
    void end(const QString &answer, const QString &error, const QString &provider = {});
    void send(const QJsonObject &message);
    Settings &m_settings;
    QProcess *m_process = nullptr;
    QElapsedTimer m_clock;
    QString m_unit;
    QString m_task;
    QString m_activity;
    QString m_question;
    QStringList m_choices;
};
