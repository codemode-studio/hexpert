#pragma once

#include "download.h"
#include "settings.h"
#include <QTemporaryDir>
#include <QTimer>
#include <memory>

struct RegistryProvider {
    QString id;
    QString name;
    QString description;
    QString version;
    QString command;
    QStringList args;
    QUrl archive;
    QString member;
    QByteArray digest;

    static QList<RegistryProvider> decode(const QByteArray &bytes);
    QString source() const;
};

class ProviderRegistry : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList items READ items NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QString problem READ problem NOTIFY changed)

public:
    explicit ProviderRegistry(Settings &settings);
    ~ProviderRegistry() override;
    QVariantList items() const;
    bool busy() const { return m_busy; }
    QString problem() const { return m_problem; }
    Q_INVOKABLE void load();
    Q_INVOKABLE void add(const QString &id);
    Q_INVOKABLE void remove(const QString &id);
    Q_INVOKABLE void cancel();

signals:
    void changed();
    void added(const QString &id);

private:
    void save();
    void unpack();
    void publish();
    void fail(const QString &message);
    bool contains(const QString &id) const;
    Settings &m_settings;
    Download m_download;
    QList<RegistryProvider> m_items;
    RegistryProvider m_selected;
    std::unique_ptr<QTemporaryDir> m_stage;
    QProcess *m_unpack = nullptr;
    QTimer m_timeout;
    QString m_problem;
    bool m_busy = false;
};
