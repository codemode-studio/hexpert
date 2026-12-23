#pragma once

#include <QFutureWatcher>
#include <QJsonArray>
#include <QVariantList>

class Knowledge : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList sources READ sources NOTIFY changed)
    Q_PROPERTY(bool loading READ loading NOTIFY changed)
    Q_PROPERTY(int bytes READ bytes NOTIFY changed)
    Q_PROPERTY(int budget READ budget CONSTANT)
    Q_PROPERTY(int tokens READ tokens NOTIFY changed)
    Q_PROPERTY(bool truncated READ truncated NOTIFY changed)

public:
    explicit Knowledge(QObject *parent = nullptr);
    ~Knowledge() override;
    static constexpr int budget() { return 96000; }
    static QStringList files(const QString &path);
    static QJsonArray summary(const QJsonArray &sources);
    int revision() const { return m_revision; }
    QVariantList sources() const { return m_result.sources; }
    const QStringList &documents() const { return m_result.documents; }
    bool loading() const { return m_loading; }
    int bytes() const { return m_result.bytes; }
    int tokens() const { return m_result.tokens; }
    bool truncated() const { return m_result.truncated; }
    void refresh(const QJsonArray &sources);
    Q_INVOKABLE void reload();

signals:
    void changed();
    void loaded();

private:
    struct Snapshot {
        QVariantList sources;
        QStringList documents;
        int bytes = 0;
        int tokens = 0;
        bool truncated = false;
    };

    static Snapshot read(const QJsonArray &sources, QPromise<Snapshot> &operation);
    int m_revision = 0;
    QJsonArray m_sources;
    QFutureWatcher<Snapshot> m_scan;
    Snapshot m_result;
    bool m_loading = false;
};
