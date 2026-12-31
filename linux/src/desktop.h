#pragma once

#include "settings.h"
#include <QElapsedTimer>
#include <QImage>
#include <QMargins>
#include <QPointF>
#include <QSet>
#include <optional>

class Desktop : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantMap labels READ labels NOTIFY changed)
    Q_PROPERTY(QString problem READ problem NOTIFY changed)
    Q_PROPERTY(bool captureExclusion READ captureExclusion NOTIFY changed)

public:
    explicit Desktop(Settings &settings);
    ~Desktop() override;
    Q_INVOKABLE bool configure(bool force = false);
    void setInterruptible(bool active);
    // Reports clicks, and takes drags with Alt held for drawing.
    void setAnnotating(bool active);
    void event(const QByteArray &name);
    static QJsonObject shortcuts();
    static QJsonObject shortcuts(const Settings &settings);
    static bool validShortcut(const QJsonValue &value);
    static bool uniqueShortcuts(const QJsonObject &keys);
    static QList<QJsonObject> windows();
    static QMargins reserved(const QString &screen);
    static bool onScreen(const QJsonObject &window);
    static bool isOpen(const QJsonObject &window);
    static int workspace(const QString &screen);
    static std::optional<QPointF> dropPoint();
    static bool protectedWindow(const QJsonObject &window);
    static QByteArray query(const QStringList &args);
    static constexpr int patch = 24;
    static bool covered(const QJsonObject &window, const QPoint &at, const QImage &picture);
    static bool activate(const QJsonObject &window, bool close);
    QVariantMap labels() const;
    QString problem() const { return m_problem; }
    bool captureExclusion() const { return m_captureExclusion; }
    bool canInterrupt() const { return m_actions.contains("escape"); }
    Q_INVOKABLE void refreshPrivacy();
    Q_INVOKABLE bool assign(const QString &action, int key, int modifiers, quint32 scanCode = 0);
    Q_INVOKABLE void restore();

signals:
    void activeWindowChanged();
    void changed();
    void activated(const QString &key, bool release);
    void failed();

private:
    void applyShortcuts(const QJsonObject &keys);
    Settings &m_settings;
    QString m_prefix;
    QJsonObject m_keys;
    bool m_active = false;
    bool m_interruptible = false;
    bool m_annotating = false;
    bool m_hide = true;
    bool m_captureExclusion = false;
    bool m_bound = false;
    QString m_problem;
    QElapsedTimer m_escape;
    QSet<QString> m_actions;
};
