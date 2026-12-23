#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QObject>
#include <QVariantList>

class Settings;

class Habits : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList items READ items NOTIFY changed)
    Q_PROPERTY(QString problem READ problem NOTIFY changed)

public:
    explicit Habits(Settings &settings);
    QVariantList items() const;
    QString problem() const;
    QString primer() const;
    QDateTime changedAt() const;
    QJsonObject apply(const QString &tool, const QJsonObject &args, const QString &said);
    Q_INVOKABLE bool erase(const QString &id);
    Q_INVOKABLE bool forgetAll();
    Q_INVOKABLE void refresh();

signals:
    void changed();
    void erased();

private:
    struct Entry {
        QString id;
        QString text;
        QString said;
        QString at;
        bool operator==(const Entry &other) const {
            return id == other.id && text == other.text && said == other.said && at == other.at;
        }
    };

    static bool readFile(QList<Entry> &out, QString *error = nullptr);
    static bool saveFile(const QList<Entry> &entries);
    static bool namesAddress(const QString &text);
    bool eraseMatching(const QString &id, const QString &failureMessage);
    void syncPrivacy();

    const Settings &m_settings;
    QList<Entry> m_entries;
    QString m_problem;
    bool m_private = false;
};
