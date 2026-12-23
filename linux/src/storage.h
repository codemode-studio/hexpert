#pragma once

#include <QDir>
#include <QSaveFile>
#include <QStandardPaths>

namespace Storage {
inline QString root() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/hexpert";
}

inline bool ensureDirectory(const QString &path) {
    if (QDir(path).exists())
        return true;
    const auto parent = QFileInfo(path).absolutePath();
    return QDir().mkpath(parent)
        && (QDir().mkdir(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner) || QDir(path).exists());
}

inline bool write(const QString &path, const QByteArray &data) {
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)
        && file.write(data) == data.size() && file.commit();
}
}
