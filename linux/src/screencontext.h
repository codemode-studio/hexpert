#pragma once

#include "actionjob.h"
#include <QElapsedTimer>
#include <QJsonObject>
#include <QString>
#include <QTimer>

class Actions;
class Apps;
class Settings;

class ScreenContext : public QObject {
    Q_OBJECT

public:
    ScreenContext(Settings &settings, Actions &actions);
    ~ScreenContext() override;
    void prepare();
    void clear();
    void addTo(QJsonObject &params, const Apps &apps);
    // The window in front, when the request says its title or its app's name.
    QJsonObject mentionedWindow(const QString &request, const Apps &apps) const;
    QJsonObject matchingWindow(const QString &name, const Apps &apps) const;
    static QString summarizeText(const QJsonObject &result);

private:
    bool allowed() const;
    void finish(const QJsonObject &result);

    Settings &m_settings;
    Actions &m_actions;
    ActionJob m_job{this};
    QTimer m_timeout;
    QJsonObject m_policy;
    QJsonObject m_window;
    QJsonObject m_pendingPolicy;
    QJsonObject m_pending;
    QString m_text;
    QElapsedTimer m_capturedAt;
};
