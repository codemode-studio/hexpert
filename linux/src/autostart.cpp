#include "autostart.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>

Autostart::Autostart(Settings &settings) : m_settings(settings), m_enabled(settings.data()["openAtLogin"].toBool()) {
    connect(&settings, &Settings::changed, this, [this] {
        const bool enabled = m_settings.data()["openAtLogin"].toBool();
        sync(std::exchange(m_enabled, enabled) != enabled);
    });
    sync(false);
}

QString Autostart::path() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/autostart/hexpert.desktop";
}

void Autostart::sync(bool changed) {
    if (!m_settings.data()["setupComplete"].toBool() || m_settings.saveFailed())
        return;
    const QFileInfo entry(path());
    if (m_enabled) {
        // An entry the user edited or turned off in their desktop settings stays as they left it.
        if (entry.exists() || entry.isSymLink())
            return;
        QSaveFile file(path());
        if (!QDir().mkpath(entry.path()) || !file.open(QIODevice::WriteOnly))
            return qWarning("Could not turn on Open at Login: %s", qPrintable(file.errorString()));
        auto program = QCoreApplication::applicationDirPath() + "/hexpert";
        for (const QChar special : QStringLiteral("\\\"`$"))
            program.replace(special, QString('\\') + special);
        file.write("[Desktop Entry]\nType=Application\nName=Hexpert\nIcon=hexpert\nExec=\"" + program.replace('%', "%%").toUtf8() + "\"\n");
        if (!file.commit())
            qWarning("Could not turn on Open at Login: %s", qPrintable(file.errorString()));
    } else if (changed) {
        if (entry.isFile() && !entry.isSymLink())
            QFile::remove(path());
    } else if (entry.isFile() && !QSettings(path(), QSettings::IniFormat).value("Desktop Entry/Hidden").toBool()) {
        m_settings.setValue("openAtLogin", true);
    }
}
