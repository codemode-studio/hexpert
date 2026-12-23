#pragma once

#include "download.h"
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>
#include <memory>

class DecisionStore : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool installed READ installed NOTIFY changed)
    Q_PROPERTY(bool supported READ supported CONSTANT)
    Q_PROPERTY(bool installing READ installing NOTIFY changed)
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(QString problem READ problem NOTIFY changed)

public:
    DecisionStore();
    ~DecisionStore() override;
    static QString modelPath();
    static QString serverPath();
    static bool installed();
    static bool supported();
    bool installing() const { return bool(m_stage); }
    double progress() const { return m_progress; }
    QString problem() const { return m_problem; }
    Q_INVOKABLE void install();
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void remove();

signals:
    void changed();
    void progressChanged();
    void reconfigure();

private:
    void download(bool model);
    void unpack();
    void publish();
    void clear();
    void fail(const QString &message);
    Download m_download;
    std::unique_ptr<QTemporaryDir> m_stage;
    QTimer m_timeout;
    QProcess *m_unpack = nullptr;
    QString m_problem;
    bool m_model = false;
    double m_progress = 0;
};
