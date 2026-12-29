#pragma once

#include <QObject>
#include <QProcess>

// The user's ChatGPT sign-in. The hexpert-chatgpt helper does the work and reports each step as a line of JSON.
class ChatGpt : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool signedIn READ signedIn NOTIFY changed)
    Q_PROPERTY(bool connecting READ connecting NOTIFY changed)
    Q_PROPERTY(QString email READ email NOTIFY changed)
    Q_PROPERTY(QString step READ step NOTIFY changed)

public:
    static constexpr auto id = "chatgpt";
    static constexpr auto command = "hexpert-chatgpt";
    static QString helper();
    explicit ChatGpt(const QString &program = helper());
    ~ChatGpt() override;
    bool signedIn() const { return m_state == SignedIn; }
    bool connecting() const { return m_state == InBrowser || m_state == SettingUp; }
    QString email() const { return m_email; }
    // What stands between the user and a working sign-in. Empty when nothing does.
    QString step() const;
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void signIn();
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void signOut();
    Q_INVOKABLE void remove();

signals:
    void changed();
    void open(const QUrl &url);
    void connected();

private:
    enum State { SignedOut, InBrowser, SettingUp, SignedIn };
    void run(const QString &command, State state);
    void read();
    void receive(const QJsonObject &event);
    void set(State state);
    void drop();
    QString m_program;
    QProcess *m_process = nullptr;
    State m_state = SignedOut;
    int m_percent = 0;
    QString m_email;
    QString m_problem;
};
