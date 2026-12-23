#pragma once

#include "filepicker.h"
#include <QVariantMap>

class QDBusMessage;
class QDBusPendingCallWatcher;

class PortalFilePicker final : public FilePicker {
    Q_OBJECT

public:
    ~PortalFilePicker() override;
    void open(bool folder) override;
    void cancel() override;

private slots:
    void received(uint status, const QVariantMap &results, const QDBusMessage &message);

private:
    bool subscribe(const QString &path);
    void clear();
    QString m_path;
    QDBusPendingCallWatcher *m_watcher = nullptr;
};
