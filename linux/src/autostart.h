#pragma once

#include "settings.h"

// Keeps the desktop's autostart entry in step with the Open at Login setting.
class Autostart : public QObject {
    Q_OBJECT

public:
    explicit Autostart(Settings &settings);

private:
    void sync(bool changed);
    static QString path();
    Settings &m_settings;
    bool m_enabled;
};
