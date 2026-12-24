#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QVariantList>
#include <memory>

class ModelStore : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList available READ available NOTIFY changed)
    Q_PROPERTY(QString installing READ installing NOTIFY changed)
    Q_PROPERTY(QString problem READ problem NOTIFY changed)

public:
    static constexpr QLatin1String defaultId{"parakeet_v3"};
    ~ModelStore() override;
    static QString directory(const QString &id);
    static QProcessEnvironment environment(const QString &path);
    QJsonArray merge(const QJsonArray &catalog);
    QVariantList available() const { return m_available; }
    QString installing() const { return m_job["id"].toString(); }
    QString problem() const { return m_problem; }
    Q_INVOKABLE void install(const QString &id);
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void remove(const QString &id);

signals:
    void changed();
    void installed(const QString &id);
    void removed(const QString &id);

private:
    void finish(bool success);
    void fail(const QString &reason);
    QVariantList m_available;
    QHash<QString, QJsonObject> m_downloads;
    std::unique_ptr<QTemporaryDir> m_staging;
    QProcess *m_process = nullptr;
    QJsonObject m_job;
    QString m_problem;
};
