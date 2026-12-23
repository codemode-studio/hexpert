#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QTemporaryDir>
#include <QTimer>
#include <memory>
#include <optional>

class Chimes : public QObject {
    Q_OBJECT

public:
    enum class Sound {
        Listening,
        Stopped,
        Question,
    };

    static constexpr qint64 questionDelayMs = 20000;

    explicit Chimes(QObject *parent = nullptr);
    ~Chimes() override;

    void play(Sound sound);
    void stop();

private:
    static QString resourcePath(Sound sound);
    static QString fileName(Sound sound);
    QString ensureFile(Sound sound);
    void startNext();
    void retire(QProcess *process);
    void cleanup(QProcess *process);

    std::unique_ptr<QTemporaryDir> m_dir;
    QHash<int, QString> m_files;
    QTimer m_dispatch;
    QElapsedTimer m_asked;
    std::optional<Sound> m_pending;
    QProcess *m_active = nullptr;
    QList<QProcess *> m_retiring;
};
