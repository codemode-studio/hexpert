#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <memory>

struct _GDesktopAppInfo;

class Apps {
public:
    struct ControllableApp {
        QString id;
        QString name;
        QString executable;
        QString desktopFile;
        QString exec;
        bool webBrowser = false;
        bool wrapper = false;
    };

    Apps();
    QJsonArray choices() const;
    QJsonArray controllable() const;
    QList<QJsonObject> targets(const QJsonObject &policy) const;
    bool launch(const QString &id) const;
    QJsonObject activeWindow(const QString &id) const;
    QString name(const QString &id) const;
    QJsonObject window(const QString &id) const { return m_windows.value(id); }

    bool controllableApp(const QString &id, ControllableApp &out) const;
    QString uniqueAppIdForName(const QString &displayName, bool *ambiguous = nullptr) const;
    static bool validDesktopId(const QString &id);
    static bool inspectDesktopEntry(struct _GDesktopAppInfo *dapp, const QString &id, ControllableApp &out);

private:
    QString classOwner(const QString &label) const;
    QString safeClassOwner(const QString &label) const;
    QString matchControllableId(const QJsonObject &window, const QString &executable) const;

    QHash<QString, std::shared_ptr<struct _GAppInfo>> m_apps;
    QHash<QString, QJsonObject> m_windows;
    QHash<QString, ControllableApp> m_controllable;
    QHash<QString, QString> m_classOwners;
    QHash<QString, QString> m_shortOwners;
    QHash<QString, QString> m_nameOwners;
    QSet<QString> m_blockedClasses;
    QSet<QString> m_runningControllable;
};
